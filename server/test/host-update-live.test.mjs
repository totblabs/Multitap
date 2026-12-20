// update-live-v1 (host-update.mjs): a connection that shows a picture goes on
// while its Host downloads its update, and ends when the Host's service stops
// for the installer. The synthetic Host and client speak as the real ones do.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { desktop, machine, marked, opening, picture, streaming, type, until } from './session-carry-peers.mjs';

const [from, to] = ['1.1.90', '1.1.93'], filename = `Multitap-Host-${to}-windows-x64.exe`;
const release = { product: 'host', format: 'installer', version: to, filename, url: '/downloads/' + filename, size: 1000, sha256: 'a'.repeat(64) };

async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), peers = [];
  store.addUser({ name: 'alice', role: 'user', passwordHash: 'fixture-unused' });
  store.syncProxmox([{ vmid: 171, node: 'fixture', name: 'VM 171', status: 'running' }], 'fixture'); store.assign('alice', desktop);
  const alice = newToken(), hostToken = newToken(), code = newToken();
  store.createSession(store.findUser('alice'), tokenHash(alice), Date.now(), 3600000, 'client');
  store.issueEnrollment(desktop, machine, tokenHash(code), 'fixture');
  store.consumeEnrollment(tokenHash(code), machine, { hostname: 'Fixture', version: from, tokenHash: tokenHash(hostToken) });
  const server = await buildServer({ store, vault, proxmox: { consoleIdentity: async () => ({}) }, publicOrigin: 'https://update-fixture.example', logger: { error: value => assert.fail(value) },
    relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, hostUpdateOptions: { tickMs: 20, retryMs: 0, catalog: async () => [release] } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const f = { store, server, alice, hostToken, peers, base: '127.0.0.1:' + server.address().port }; opening(f);
  t.after(async () => { for (const ws of peers) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  // A Host that announces updates, of this version; with the result of the last one when it has it.
  f.updatable = async (version = from, result) => {
    const host = await f.host(); host.json({ type: 'host.update.hello', protocol: 'host-update-v1', version, ...(result ? { result } : {}) }); await host.take(type('host.update.hello.ack'));
    return host;
  };
  f.update = (disconnectSessions = true) => f.call(`/desktops/${desktop}/host-update`, 'POST', { version: to, disconnectSessions });
  f.operation = () => server.relay.hostUpdate.operations.get(desktop);
  f.reason = id => store.db.prepare('SELECT end_reason FROM usage_connections WHERE session_id=?').get(id)?.end_reason ?? null;
  return f;
}
const telling = (host, requestId) => (state, code = '', more = {}) => host.json({ type: 'host.update.status', requestId, state, code, version: from, ...more });
let marker = 10;
// The picture still reaches the client, over the connection it had.
async function watching(f, host, s) { assert.equal(s.client.readyState, 1); host.send(picture(s.epoch, false, ++marker)); await s.client.take(marked(marker)); assert.equal(f.server.relay.sessions.size, 1); }

test('A watched picture goes on until the Host stops for the installer, and then the client is told of the update', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  const asked = await f.update(); assert.equal(asked.status, 202); assert.equal(asked.body.hostUpdate.operation.status, 'dispatched');
  const start = await host.take(type('host.update.start')); assert.equal(start.disconnectSessions, true);
  const tell = telling(host, start.requestId);
  tell('accepted'); await watching(f, host, s);
  tell('downloading', '', { received: 500, total: 1000 }); await until(() => f.operation().progress === 50); await watching(f, host, s);
  // Nobody else comes in meanwhile, and the desktop is not turned off under the update.
  const second = await f.call(`/desktops/${desktop}/connect`, 'POST', { mode: 'stream', options: {} }); assert.equal(second.status, 409); assert.equal(second.body.error.code, 'host_update_in_progress');
  assert.throws(() => f.server.relay.assertPowerAllowed(desktop), { code: 'host_update_in_progress' });
  tell('verifying'); await watching(f, host, s);
  tell('installing'); await until(() => f.operation().status === 'installing'); await watching(f, host, s);
  assert.equal(host.messages.some(type('session.stop')), false); assert.equal(s.client.messages.some(type('session.ended')), false);
  host.json({ type: 'host.closing', reason: 'service_stopping' });
  assert.equal((await s.client.take(type('session.ended'))).reason, 'host_update'); assert.deepEqual(await s.client.ended, { code: 1000, reason: 'host_update' });
  assert.equal(f.server.relay.sessions.size, 0); await until(() => f.reason(s.id) === 'host_update');
  const back = await f.updatable(to, { requestId: start.requestId, state: 'completed', code: '', version: to, rebootRequired: false });
  assert.equal(f.operation().status, 'completed');
  await streaming(f, back);
});

test('A download that fails ends no connection', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  assert.equal((await f.update()).status, 202); const start = await host.take(type('host.update.start')), tell = telling(host, start.requestId);
  tell('accepted'); tell('downloading', '', { received: 0, total: 1000 }); tell('failed', 'download_failed');
  await until(() => f.operation().status === 'failed'); assert.equal(f.operation().code, 'download_failed');
  await delay(60); await watching(f, host, s); assert.equal(f.reason(s.id), null);
  f.server.relay.assertPowerAllowed(desktop);
  // Asked again, it is the same as the first time.
  assert.equal((await f.update()).status, 202); assert.notEqual((await host.take(type('host.update.start'))).requestId, start.requestId); await watching(f, host, s);
});

test('A Host whose line drops during the download keeps its connection; one that drops while it installs does not', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  assert.equal((await f.update()).status, 202); const start = await host.take(type('host.update.start'));
  telling(host, start.requestId)('downloading', '', { received: 100, total: 1000 }); await until(() => f.operation().status === 'downloading');
  host.terminate(); await s.client.take(type('session.resuming')); assert.equal(f.server.relay.sessions.size, 1);
  const again = await f.updatable(); again.json({ type: 'host.session.resume', sessions: [s.id] }); await again.take(type('host.session.resumed')); await s.client.take(type('session.resumed'));
  again.send(picture(s.epoch, true, 5)); await s.client.take(marked(5));
  telling(again, start.requestId)('installing'); await until(() => f.operation().status === 'installing'); await watching(f, again, s);
  again.terminate(); assert.equal((await s.client.take(type('session.ended'))).reason, 'host_update');
});

test('An update that waits for the connection to end still waits for it', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  const asked = await f.update(false); assert.equal(asked.body.hostUpdate.operation.status, 'waiting'); assert.equal(asked.body.hostUpdate.operation.code, 'session_active');
  await delay(80); assert.equal(host.messages.some(type('host.update.start')), false); await watching(f, host, s);
});
