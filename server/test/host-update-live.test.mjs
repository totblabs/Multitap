// update-live-v1 (host-update.mjs): a connection that shows a picture goes on
// while its Host downloads its update, and ends when the Host's service stops
// for the installer; what waits for the Host is told when the update is over.
// The synthetic Host and client speak as the real ones do.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { capabilities, desktop, machine, marked, opening, picture, request, streaming, type, until } from './session-carry-peers.mjs';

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

test('A Host that loses its line and then stops for the installer ends the connection as an update too', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  assert.equal((await f.update()).status, 202); const start = await host.take(type('host.update.start'));
  telling(host, start.requestId)('downloading', '', { received: 100, total: 1000 }); await until(() => f.operation().status === 'downloading');
  host.terminate(); await s.client.take(type('session.resuming'));
  // The new service is up before its installer is done, and it has kept no connection.
  const back = await f.updatable(to, { requestId: start.requestId, state: 'installing', code: '', version: to, rebootRequired: false });
  assert.equal(f.operation().status, 'installing');
  back.json({ type: 'host.session.resume', sessions: [] });
  assert.equal((await s.client.take(type('session.ended'))).reason, 'host_update');
});

test('A download that failed with the line of its Host is known as soon as the Host is back', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  assert.equal((await f.update()).status, 202); const start = await host.take(type('host.update.start'));
  telling(host, start.requestId)('downloading', '', { received: 100, total: 1000 }); await until(() => f.operation().status === 'downloading');
  host.terminate(); await s.client.take(type('session.resuming'));
  const again = await f.updatable(from, { requestId: start.requestId, state: 'failed', code: 'download_failed', version: from, rebootRequired: false });
  assert.equal(f.operation().status, 'failed'); assert.equal(f.operation().code, 'download_failed'); f.server.relay.assertPowerAllowed(desktop);
  again.json({ type: 'host.session.resume', sessions: [s.id] }); await again.take(type('host.session.resumed')); again.send(picture(s.epoch, true, 5)); await s.client.take(marked(5));
});

test('A connection goes on, over a lost line too, while the installer waits for another installation, and ends when the Host stops for it', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  assert.equal((await f.update()).status, 202); const start = await host.take(type('host.update.start')), waits = who => telling(who, start.requestId)('installing', 'installer_waiting');
  telling(host, start.requestId)('installing'); waits(host); await until(() => f.operation().code === 'installer_waiting'); await watching(f, host, s);
  // Nothing has been stopped there: this is a line like any other.
  host.terminate(); await s.client.take(type('session.resuming')); assert.equal(f.server.relay.sessions.size, 1);
  const again = await f.updatable(from, { requestId: start.requestId, state: 'installing', code: '', version: from, rebootRequired: false });
  again.json({ type: 'host.session.resume', sessions: [s.id] }); await again.take(type('host.session.resumed')); await s.client.take(type('session.resumed'));
  again.send(picture(s.epoch, true, 5)); await s.client.take(marked(5));
  waits(again); await until(() => f.operation().code === 'installer_waiting'); await watching(f, again, s);
  // Who asks for the Host is not told that it can connect: it would be refused.
  let answered = null; const wait = f.call(`/desktops/${desktop}/host-ready`).then(value => (answered = value)); await delay(60); assert.equal(answered, null);
  const before = f.operation().checkedAt; await delay(5);
  again.json({ type: 'host.closing', reason: 'service_stopping' });
  assert.equal((await s.client.take(type('session.ended'))).reason, 'host_update'); await until(() => f.reason(s.id) === 'host_update');
  // The wait is over, and what follows is the installation.
  assert.equal(f.operation().status, 'installing'); assert.equal(f.operation().code, ''); assert.ok(f.operation().checkedAt > before);
  const back = await f.updatable(to, { requestId: start.requestId, state: 'completed', code: '', version: to, rebootRequired: false });
  assert.equal((await wait).body.ready, true); await streaming(f, back);
});

test('An update that waits for the connection to end still waits for it', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  const asked = await f.update(false); assert.equal(asked.body.hostUpdate.operation.status, 'waiting'); assert.equal(asked.body.hostUpdate.operation.code, 'session_active');
  await delay(80); assert.equal(host.messages.some(type('host.update.start')), false); await watching(f, host, s);
});

test('A connection that shows no picture yet ends at once, and the Host gets the update when it has put the screen back', async t => {
  const f = await fixture(t), host = await f.updatable();
  const answer = await f.call(`/desktops/${desktop}/connect`, 'POST', request), client = await f.client(answer.body.sessionId); await host.take(type('session.start'));
  assert.equal((await f.update()).body.hostUpdate.operation.status, 'waiting');
  assert.equal((await client.take(type('session.ended'))).reason, 'host_update');
  const stop = await host.take(type('session.stop')); await delay(60); assert.equal(host.messages.some(type('host.update.start')), false, 'the installer would stop the service while it prepares the screen');
  host.json({ type: 'host.session.stopped', sessionId: stop.sessionId, sessionStopProtocol: 'stop-v1', stopRequestId: stop.stopRequestId, workerQuiescent: true, profileRequired: true, profileRestored: true });
  host.json({ type: 'host.capabilities', capabilities });
  await host.take(type('host.update.start'));
});

test('Nobody takes a watched desktop over while its Host updates: that would end the picture for a connection that is refused', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  const free = await f.call(`/desktops/${desktop}/takeover-context`, 'POST', {}, { 'X-Multitap-Takeover-Context': 'v1' });
  assert.equal(free.body.error.code, 'desktop_busy');
  await f.update(); await host.take(type('host.update.start'));
  for (const path of ['takeover-context', 'takeover']) {
    const refused = await f.call(`/desktops/${desktop}/${path}`, 'POST', {}, path === 'takeover-context' ? { 'X-Multitap-Takeover-Context': 'v1' } : {});
    assert.equal(refused.status, 409); assert.equal(refused.body.error.code, 'host_update_in_progress', path);
  }
  await watching(f, host, s);
});

test('Who waits for the Host is answered when its installer has said how it ended, not while it still works', async t => {
  const f = await fixture(t), host = await f.updatable(), s = await streaming(f, host);
  await f.update(); const start = await host.take(type('host.update.start')); telling(host, start.requestId)('installing'); await until(() => f.operation().status === 'installing');
  host.terminate(); assert.equal((await s.client.take(type('session.ended'))).reason, 'host_update');
  let answered = null; const wait = f.call(`/desktops/${desktop}/host-ready`).then(value => (answered = value));
  const back = await f.updatable(to, { requestId: start.requestId, state: 'installing', code: '', version: to, rebootRequired: false });
  await delay(80); assert.equal(answered, null, 'a connection would still be refused'); assert.equal(f.operation().status, 'installing');
  back.json({ type: 'host.update.status', requestId: start.requestId, state: 'completed', code: '', version: to, rebootRequired: false });
  assert.deepEqual((await wait).body, { protocol: 'host-ready-wait-v1', ready: true }); assert.equal(f.operation().status, 'completed');
  await streaming(f, back);
});
