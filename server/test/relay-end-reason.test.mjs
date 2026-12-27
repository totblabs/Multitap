// Why a live stream ended when its sign-in did: the first thing to notice the
// end can be the client's next message or a media packet instead of the
// periodic check, and all of them must record and report the same true reason.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { WebSocket } from 'ws';
import { setTimeout as delay } from 'node:timers/promises';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { requests, options, packet, info, acknowledgement, keyboard } from './track-fixture.mjs';

const origin = 'https://end-reason-fixture.example', password = 'End-reason-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789ae1', idleMs = 60000;
const hostCapabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1',
  videoTrackProtocol: 'tracks-v1', trackViewportProvisioning: true, monitors: requests.map(t => ({ id: t.id, width: t.width, height: t.height, primary: t.id === '0' })) };
let passwordHash;

// The periodic checks are a minute apart here, so only the event under test can notice.
async function fixture(t) {
  passwordHash ??= await hashPassword(password);
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), sockets = [];
  store.addUser({ name: 'admin', passwordHash, role: 'admin' }); store.addUser({ name: 'alice', passwordHash });
  store.syncProxmox([{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }], 'fixture'); store.assign('alice', 'pve-170');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  store.saveSetting('proxmox_initialized', '1', 'fixture');
  let ahead = 0;
  const server = await buildServer({ store, vault, proxmox: { machineIdentity: async () => ({ machineUuid }) }, publicOrigin: origin,
    sessionAccessOptions: { now: () => Date.now() + ahead, policy: { idleTimeoutMs: idleMs, warningMs: 10000 } },
    relayOptions: { authorizationMs: 60000, heartbeatMs: 60000 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const call = async (path, { method = 'GET', data, token, cookie, csrf, intent, code } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}),
      ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}),
      ...(intent ? { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': intent } : {}), ...(code ? { 'X-Multitap-Update-Code': code } : {}) }, body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json(), headers: response.headers };
  };
  const open = (path, authorization) => new Promise((resolve, reject) => {
    const ws = new WebSocket(base.replace('http:', 'ws:') + path, { headers: { Authorization: authorization }, perMessageDeflate: false });
    sockets.push(ws); ws.once('error', reject);
    const queue = [], waiters = [];
    ws.on('message', (data, binary) => {
      const value = binary ? data : JSON.parse(data.toString('utf8')), index = waiters.findIndex(w => w.wants(value));
      if (index >= 0) waiters.splice(index, 1)[0].resolve(value); else queue.push(value);
    });
    ws.take = wants => { const index = queue.findIndex(wants); return index >= 0 ? Promise.resolve(queue.splice(index, 1)[0])
      : Promise.race([new Promise(resolve => waiters.push({ wants, resolve })), delay(3000).then(() => { throw Error('message_timeout'); })]); };
    ws.json = value => ws.send(JSON.stringify(value));
    ws.once('open', () => resolve(ws));
  });
  const adminLogin = await call('/admin/login', { method: 'POST', data: { username: 'admin', password } });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: adminLogin.body.csrfToken };
  const code = (await call('/admin/desktops/pve-170/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const hostToken = (await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '0.2.160' } })).body.hostToken;
  const signIn = (intent, code) => call('/auth/login', { method: 'POST', data: { username: 'alice', password }, intent, code });
  const login = await signIn('confirmable-v1'); assert.equal(login.status, 200, JSON.stringify(login.body));
  return { store, server, call, open, signIn, hostToken, admin, token: login.body.sessionToken, idle: () => { ahead += idleMs + 1; }, setBack: ms => { ahead -= ms; } };
}
const named = type => value => !Buffer.isBuffer(value) && value.type === type;
async function stream(f, { tracks = false } = {}) {
  const host = await f.open('/api/v1/hosts/channel', 'Host ' + f.hostToken);
  host.json({ type: 'host.capabilities', capabilities: hostCapabilities }); await host.take(named('host.capabilities.ack'));
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.token, data: { mode: 'stream', options, ...(tracks ? { mediaProtocol: 'tracks-v1', tracks: requests } : {}) } });
  assert.equal(connection.status, 200, JSON.stringify(connection.body));
  const client = await f.open('/api/v1/sessions/' + connection.body.sessionId, 'Bearer ' + f.token), start = await host.take(named('session.start'));
  if (!tracks) return { id: start.sessionId, host, client };
  const tunnel = await f.open(new URL(start.tunnelUrl).pathname, 'Host ' + f.hostToken);
  tunnel.json(info(start.sessionId)); await client.take(named('stream.tracks.info'));
  for (const track of ['0', '1']) { tunnel.send(packet({ track, pts: 1 })); await client.take(Buffer.isBuffer); }
  client.json(acknowledgement(info(start.sessionId))); await tunnel.take(named('stream.tracks.ready'));
  return { id: start.sessionId, host, client, tunnel };
}
const recorded = (f, id) => f.store.db.prepare('SELECT end_reason FROM usage_connections WHERE session_id=?').get(id).end_reason;
async function endsWith(f, s, reason) {
  assert.equal((await s.client.take(named('session.ended'))).reason, reason);
  assert.equal(recorded(f, s.id), reason);
  assert.equal(f.server.relay.sessions.has(s.id), false);
}

test('an idle sign-out noticed by the client\'s next message ends the stream as an idle sign-out', async t => {
  const f = await fixture(t), s = await stream(f);
  f.idle(); s.client.json({ type: 'ping', id: 'after-the-deadline' });
  await endsWith(f, s, 'session_idle_timeout');
});

test('an idle sign-out noticed by input ends the stream as an idle sign-out', async t => {
  const f = await fixture(t), s = await stream(f, { tracks: true });
  f.idle(); s.client.json(keyboard());
  await endsWith(f, s, 'session_idle_timeout');
});

test('a server clock set back after the sign-in does not end the stream at the next key', async t => {
  const f = await fixture(t), s = await stream(f, { tracks: true });
  f.setBack(300000); s.client.json(keyboard());
  assert.equal((await s.tunnel.take(named('input'))).event, 'key');
  assert.equal(f.server.relay.sessions.has(s.id), true);
});

test('an idle sign-out noticed by a media packet of independent outputs ends them as an idle sign-out', async t => {
  const f = await fixture(t), s = await stream(f, { tracks: true });
  f.idle(); s.tunnel.send(packet({ track: '0', pts: 2 }));
  await endsWith(f, s, 'session_idle_timeout');
});

test('a sign-in replaced elsewhere ends the stream with that reason, whoever notices first', async t => {
  const f = await fixture(t), s = await stream(f);
  const challenge = (await f.signIn('confirmable-v1')).body.error.details.challengeToken;
  // The confirmation itself rechecks the sessions: its own answer carries the reason.
  const confirmed = f.call('/auth/login/confirm', { method: 'POST', data: { challengeToken: challenge, confirm: true }, intent: 'confirmable-v1' });
  await endsWith(f, s, 'pc_login_replaced');
  assert.equal((await confirmed).status, 200);
});

test('an app that goes on after its own update ends the stream it left behind as its sign-out would', async t => {
  const f = await fixture(t), s = await stream(f), { code } = (await f.call('/auth/update-code', { method: 'POST', token: f.token, data: {} })).body;
  const back = f.signIn('recovery-v1', code); await endsWith(f, s, 'authorization_revoked');
  assert.equal((await back).status, 200); assert.equal((await f.call('/auth/me', { token: f.token })).body.error.code, 'session_expired');
});

test('a withdrawn assignment and a sign-out still end the stream as a changed permission', async t => {
  const f = await fixture(t), first = await stream(f);
  f.store.db.prepare('DELETE FROM assignments WHERE desktop_id=?').run('pve-170');
  first.client.json({ type: 'ping', id: 'unassigned' });
  await endsWith(f, first, 'authorization_revoked');
});

test('a stream the app ends after its own failure is recorded as that; a plain or unknown stop stays the user\'s own', async t => {
  const f = await fixture(t);
  const stops = [[{ type: 'session.stop', reason: 'client_failed' }, 'client_failed'], [{ type: 'session.stop' }, 'client_stopped'],
    [{ type: 'session.stop', reason: 'decoder_stalled' }, 'client_stopped'], [{ type: 'session.stop', reason: ['client_failed'] }, 'client_stopped']];
  const host = await f.open('/api/v1/hosts/channel', 'Host ' + f.hostToken);
  host.json({ type: 'host.capabilities', capabilities: hostCapabilities }); await host.take(named('host.capabilities.ack'));
  for (const [message, reason] of stops) {
    const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.token, data: { mode: 'stream', options } });
    assert.equal(connection.status, 200, JSON.stringify(connection.body));
    const client = await f.open('/api/v1/sessions/' + connection.body.sessionId, 'Bearer ' + f.token), start = await host.take(named('session.start'));
    client.json(message);
    await endsWith(f, { id: start.sessionId, host, client }, reason);
    assert.equal((await host.take(named('session.stop'))).reason, reason, 'the Host is told the same');
  }
});
