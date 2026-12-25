// display-settle-v1 (display-settle.mjs): a stream asked for while Windows is
// rebuilding the desktop's screens waits for them instead of being refused.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { EventEmitter } from 'node:events';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { DisplaySettleWaits, observeDisplayReady } from '../src/display-settle.mjs';

const origin = 'https://settle-fixture.example';
const password = 'Settle-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789abc';
const shown = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true };
const settling = { ...shown, virtualDisplayReady: false };

async function fixture(t, settleMs = 5000) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash });
  store.syncProxmox([{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-170');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  const proxmox = { machineIdentity: async () => ({ machineUuid }), inventory: async () => [{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }] };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 60000, displaySettleOptions: { settleMs } }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`;
  let open = true, channel;
  const closed = () => { if (!open) return; open = false; return new Promise(resolve => server.close(resolve)); };
  t.after(async () => { channel?.terminate(); await closed(); store.close(); });
  async function call(path, { method = 'GET', data, token, cookie, csrf, signal } = {}) {
    const response = await fetch(base + '/api/v1' + path, { method, signal,
      headers: { ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}) },
      body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json(), headers: response.headers };
  }
  const adminLogin = await call('/admin/login', { method: 'POST', data: { username: 'admin', password } });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: adminLogin.body.csrfToken };
  const alice = (await call('/auth/login', { method: 'POST', data: { username: 'alice', password } })).body.sessionToken;
  const code = (await call('/admin/desktops/pve-170/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const { hostToken } = (await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '0.2.0' } })).body;
  channel = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostToken }, perMessageDeflate: false });
  channel.on('error', () => {});
  await new Promise((resolve, reject) => { channel.once('open', resolve); channel.once('error', reject); });
  const seen = []; channel.on('message', (data, binary) => { if (!binary) seen.push(JSON.parse(data.toString('utf8'))); });
  const until = async check => { for (let i = 0; i < 300; ++i) { if (check()) return; await delay(10); } assert.fail('never came true'); };
  // The Host's own words, sent and acknowledged.
  const report = async capabilities => {
    const acks = () => seen.filter(value => value.type === 'host.capabilities.ack').length, before = acks();
    channel.send(JSON.stringify({ type: 'host.capabilities', capabilities })); await until(() => acks() > before);
  };
  const connect = async options => { const began = performance.now(), answer = await call('/desktops/pve-170/connect', { method: 'POST', token: alice, data: { mode: 'stream' }, ...options }); return { ...answer, ms: performance.now() - began }; };
  const relay = server.relay;
  return { store, server, relay, channel, seen, report, connect, closed, until, alice };
}

test('A stream asked for while the screens are being rebuilt waits for them and is granted', async t => {
  const f = await fixture(t);
  await f.report(shown); await f.report(settling);
  const asked = f.connect();
  await f.until(() => f.relay.displaySettles.size === 1);
  assert.equal(f.relay.sessions.size, 0, 'nothing begins before the display is there');
  await delay(120); await f.report(settling); // another report of the same state changes nothing
  assert.equal(f.relay.displaySettles.size, 1);
  await f.report(shown);
  const answer = await asked;
  assert.equal(answer.status, 200, JSON.stringify(answer.body));
  assert.ok(answer.ms < 3000, `answered ${answer.ms.toFixed(0)} ms after it was asked`);
  assert.equal(f.relay.displaySettles.size, 0);
});

test('A display that does not come back is refused when its time is over, and at once from then on', async t => {
  const f = await fixture(t, 400);
  await f.report(shown); await f.report(settling);
  const first = await f.connect();
  assert.equal(first.status, 409); assert.equal(first.body.error.details.reason, 'virtual_display_required');
  assert.ok(first.ms >= 200, `it was refused after ${first.ms.toFixed(0)} ms`);
  await f.report(settling); // the time began with the change, not with the latest report
  const second = await f.connect();
  assert.equal(second.status, 409);
  assert.ok(second.ms < 200, `a display known to be away held the answer for ${second.ms.toFixed(0)} ms`);
});

test('A locked Windows and a Host that goes away are not waited for', async t => {
  const f = await fixture(t);
  await f.report(shown); await f.report({ ...settling, interactiveSession: false });
  const locked = await f.connect();
  assert.equal(locked.status, 409); assert.ok(locked.ms < 1000);
  assert.equal(locked.body.error.details.reason, 'no_interactive_session');
  await f.report(settling); // signed in now: this is when its display begins to be set up
  const asked = f.connect();
  await f.until(() => f.relay.displaySettles.size === 1);
  f.channel.terminate();
  const gone = await asked;
  assert.equal(gone.status, 409); assert.equal(gone.body.error.code, 'host_not_registered'); assert.ok(gone.ms < 3000);
});

test('A sign-in or an assignment that ends during the wait gets no stream', async t => {
  const f = await fixture(t);
  await f.report(shown); await f.report(settling);
  const unassigned = f.connect();
  await f.until(() => f.relay.displaySettles.size === 1);
  f.store.db.prepare("DELETE FROM assignments WHERE desktop_id='pve-170'").run(); await f.report(shown);
  assert.equal((await unassigned).status, 404);
  f.store.assign('alice', 'pve-170'); await f.report(settling);
  const signedOut = f.connect();
  await f.until(() => f.relay.displaySettles.size === 1);
  f.store.db.prepare('DELETE FROM sessions WHERE user_id=?').run(f.store.findUser('alice').id);
  await f.report(shown);
  assert.equal((await signedOut).status, 401);
  assert.equal(f.relay.sessions.size, 0);
});

test('A client that leaves begins no stream, and a closing server is not held', async t => {
  const f = await fixture(t, 60000);
  await f.report(shown); await f.report(settling);
  const leaving = new AbortController(), left = f.connect({ signal: leaving.signal }).catch(error => error);
  await f.until(() => f.relay.displaySettles.size === 1);
  leaving.abort(); await left; await f.until(() => f.relay.displaySettles.size === 0);
  await f.report(shown); await delay(50);
  assert.equal(f.relay.sessions.size, 0);
  await f.report(settling);
  const held = f.connect();
  await f.until(() => f.relay.displaySettles.size === 1);
  const began = performance.now();
  await f.closed();
  assert.notEqual((await held).status, 200);
  assert.ok(performance.now() - began < 2000, 'a held request delayed the shutdown');
});

test('Waits are bounded, and one that finds no room gets the usual answer', async () => {
  let since = 1000, now = 1000;
  const waits = new DisplaySettleWaits({ unreadySince: () => since, settleMs: 5000, maxWaits: 3, maxPerUser: 2, now: () => now });
  const a = waits.wait('pve-170', 'u1'), b = waits.wait('pve-171', 'u1');
  assert.equal(await waits.wait('pve-170', 'u1'), false);
  const response = new EventEmitter(), c = waits.wait('pve-170', 'u2', response);
  assert.equal(await waits.wait('pve-170', 'u3'), false);
  waits.wake('pve-170'); assert.equal(waits.size, 3, 'a report of the same state ended a wait');
  response.emit('close'); assert.equal(await c, true); assert.equal(waits.size, 2);
  now = 900; assert.equal(waits.left('pve-170'), 5000, 'a clock set back does not lengthen it');
  now = 6000; assert.equal(waits.left('pve-170'), 0);
  since = null; waits.wake('pve-170'); assert.equal(await a, true); assert.equal(waits.size, 1);
  waits.close(); assert.equal(await b, true); assert.equal(waits.size, 0);
  since = 6000; assert.equal(await waits.wait('pve-170', 'u1'), false, 'a closed server held a request');
});

test('The time counts from the change, and only with a signed-in Windows', () => {
  const host = {};
  observeDisplayReady(host, settling, 100); observeDisplayReady(host, settling, 200); assert.equal(host.displayUnreadyAt, 100);
  observeDisplayReady(host, { ...settling, interactiveSession: false }, 300); assert.equal(host.displayUnreadyAt, undefined);
  observeDisplayReady(host, settling, 400); assert.equal(host.displayUnreadyAt, 400);
  observeDisplayReady(host, shown, 500); assert.equal(host.displayUnreadyAt, undefined);
});
