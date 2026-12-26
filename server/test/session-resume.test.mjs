// Transparent resume (session-resume-v1 / host-resume-v1, session-resume.mjs)
// and the relay's WebSocket transport settings (tuning backlog #32, #43).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { Socket } from 'node:net';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';

const origin = 'https://resume-fixture.example';
const password = 'Resume-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789abc';
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
const serviceCapabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1' };
const resumeCapabilities = { ...serviceCapabilities, hostResumeProtocol: 'host-resume-v1' };
const tokenPattern = /^[A-Za-z0-9_-]{43}$/;

async function fixture(t, relayOptions = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash });
  store.addUser({ name: 'bobby', passwordHash: hash });
  store.syncProxmox([{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-170'); store.assign('bobby', 'pve-170');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  const proxmox = { machineIdentity: async () => ({ machineUuid }) };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 200, ...relayOptions }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`;
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  async function call(path, { method = 'GET', data, token, cookie, csrf } = {}) {
    const response = await fetch(base + '/api/v1' + path, { method,
      headers: { ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}) },
      body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json(), headers: response.headers };
  }
  const adminLogin = await call('/admin/login', { method: 'POST', data: { username: 'admin', password } });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: adminLogin.body.csrfToken };
  const alice = (await call('/auth/login', { method: 'POST', data: { username: 'alice', password } })).body.sessionToken;
  const bobby = (await call('/auth/login', { method: 'POST', data: { username: 'bobby', password } })).body.sessionToken;
  const code = (await call('/admin/desktops/pve-170/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '0.2.0' } });
  assert.equal(enrolled.status, 201);
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  return { store, server, call, alice, bobby, hostToken: enrolled.body.hostToken, wsUrl };
}
function socket(url, authorization, headers = {}, options = {}) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false, ...options });
    ws.once('error', reject);
    ws.once('unexpected-response', (_req, response) => { response.resume(); reject(Object.assign(new Error('upgrade_rejected'), { status: response.statusCode })); });
    ws.once('open', () => {
      const queue = [], waiters = [];
      ws.messages = [];
      ws.on('message', (data, binary) => {
        const value = binary ? data : JSON.parse(data.toString('utf8'));
        ws.messages.push(value);
        const index = waiters.findIndex(waiter => waiter.predicate(value));
        if (index >= 0) { const waiter = waiters.splice(index, 1)[0]; clearTimeout(waiter.timer); waiter.resolve(value); }
        else queue.push(value);
      });
      ws.take = (predicate = () => true, ms = 2000) => {
        const index = queue.findIndex(predicate);
        if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]);
        return new Promise((resolve, reject) => { const waiter = { predicate, resolve, timer: setTimeout(() => reject(new Error('message_timeout')), ms) }; waiters.push(waiter); });
      };
      // Nothing matching arrives within `ms`.
      ws.none = async (predicate, ms = 300) => { await delay(ms); assert.equal(queue.some(predicate), false, 'An unexpected message arrived'); };
      ws.json = value => ws.send(JSON.stringify(value));
      resolve(ws);
    });
  });
}
const type = name => value => !Buffer.isBuffer(value) && value.type === name;
const frame = (key, marker, size = 64) => { const bytes = Buffer.alloc(size); bytes[0] = 1; bytes[1] = key ? 1 : 0; bytes[12] = marker; return bytes; };
async function host(f, capabilities = serviceCapabilities) {
  const ws = await socket(f.wsUrl('/api/v1/hosts/channel'), 'Host ' + f.hostToken);
  ws.json({ type: 'host.capabilities', capabilities });
  const ack = await ws.take(type('host.capabilities.ack'));
  assert.equal(ack.accepted, true);
  return Object.assign(ws, { ack });
}
// A streaming session that already showed its first picture.
async function streaming(f, hostWs, { resume = true } = {}) {
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', ...(resume ? { sessionResumeProtocol: 'session-resume-v1' } : {}) } });
  assert.equal(connection.status, 200, JSON.stringify(connection.body));
  const url = f.wsUrl('/api/v1/sessions/' + connection.body.sessionId);
  const client = await socket(url, 'Bearer ' + f.alice);
  const start = await hostWs.take(type('session.start'));
  hostWs.json(streamInfo);
  await client.take(type('stream.info'));
  hostWs.send(frame(true, 1));
  assert.equal((await client.take(Buffer.isBuffer))[12], 1);
  return { connection: connection.body, id: start.sessionId, url, client };
}
const received = (ws, markers) => { ws.on('message', (data, binary) => { if (binary) markers.push(data[12]); }); return markers; };
async function arrived(markers, count) { for (let n = 0; n < 100 && markers.length < count; n++) await delay(20); return markers; }
const audits = (f, event) => f.store.db.prepare('SELECT subject FROM audit_events WHERE event=?').all(event).map(row => row.subject);

test('session-resume-v1 is offered only where the Host restarts pictures, and granted only on request', async t => {
  const f = await fixture(t);
  const plain = await host(f, { ...serviceCapabilities, keyFrameProtocol: undefined });
  const listed = async () => (await f.call('/desktops', { token: f.alice })).body.desktops[0].host.capabilities;
  assert.equal((await listed()).sessionResumeProtocol, undefined);
  const refused = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', sessionResumeProtocol: 'session-resume-v1' } });
  assert.equal(refused.status, 200); assert.equal(refused.body.sessionResumeProtocol, undefined); assert.equal(refused.body.resumeGraceMs, undefined);
  await f.call('/sessions/' + refused.body.sessionId, { method: 'DELETE', token: f.alice });
  plain.close(); await once(plain, 'close');
  const capable = await host(f);
  assert.equal(capable.ack.hostResumeProtocol, 'host-resume-v1');
  assert.equal((await listed()).sessionResumeProtocol, 'session-resume-v1');
  const ordinary = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream' } });
  assert.equal(ordinary.body.sessionResumeProtocol, undefined);
  const client = await socket(f.wsUrl('/api/v1/sessions/' + ordinary.body.sessionId), 'Bearer ' + f.alice);
  await capable.take(type('session.start'));
  await client.none(type('session.resume.token'));
  client.close(); await capable.take(type('session.stop'));
  for (let n = 0; n < 50 && f.server.relay.sessions.size; n++) await delay(20);
  const granted = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', sessionResumeProtocol: 'session-resume-v1' } });
  assert.equal(granted.status, 200, JSON.stringify(granted.body));
  assert.equal(granted.body.sessionResumeProtocol, 'session-resume-v1'); assert.equal(granted.body.resumeGraceMs, 15000 + 2 * 200);
});

test('A client is told to ask as long as the broker can still have its session, counted from a silent loss', async t => {
  const f = await fixture(t, { resumeGraceMs: 400, heartbeatMs: 300 });
  const hostWs = await host(f);
  const { url, client, connection } = await streaming(f, hostWs, { resume: true });
  const first = await client.take(type('session.resume.token'));
  assert.equal(connection.resumeGraceMs, 1000); assert.equal(first.graceMs, 1000);
  // Nothing arrives from here on, and nobody says so.
  client._socket.pause(); client.pong = () => {}; const lost = Date.now();
  await hostWs.take(type('input.reset'), 3000); const noticed = Date.now() - lost;
  // Later than the grace alone allowed, counted from the loss, and still within what was told.
  assert.ok(noticed < 700, `noticed after ${noticed} ms`); await delay(Math.max(0, 500 - noticed)); assert.equal(f.server.relay.sessions.size, 1);
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': first.token });
  assert.equal((await back.take(type('session.resumed'))).graceMs, 1000);
  await hostWs.none(type('session.stop')); client.terminate();
  // Away for good: gone by the end of the time that was told.
  back._socket.pause(); back.pong = () => {}; const again = Date.now();
  await hostWs.take(type('session.stop'), 3000); assert.ok(Date.now() - again < 1000 + 150, `kept for ${Date.now() - again} ms`); back.terminate();
});

test('An abrupt client loss keeps the stream; the same client resumes with its token and the picture restarts at an IDR', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const first = await client.take(type('session.resume.token'));
  assert.match(first.token, tokenPattern); assert.equal(first.udpRebindProtocol, 'udp-rebind-v1'); assert.equal(first.graceMs, 3400); assert.equal(first.sessionId, id); // 3 s of its own and two heartbeats
  client.terminate();
  assert.deepEqual(await hostWs.take(type('input.reset')), { type: 'input.reset', sessionId: id });
  hostWs.send(frame(false, 10)); // nobody to receive it
  await hostWs.none(type('session.stop'));
  assert.equal(f.server.relay.sessions.has(id), true);
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': first.token });
  const markers = received(back, []);
  const resumed = await back.take(type('session.resumed'));
  assert.match(resumed.token, tokenPattern); assert.notEqual(resumed.token, first.token); assert.equal(resumed.graceMs, 3400);
  assert.equal((await hostWs.take(type('stream.keyframe'))).sessionId, id);
  hostWs.send(frame(false, 11)); hostWs.send(frame(true, 12)); hostWs.send(frame(false, 13));
  assert.deepEqual(await arrived(markers, 2), [12, 13], 'Video did not restart exactly at the IDR');
  back.json({ type: 'input', event: 'move', x: .5, y: .5 });
  assert.equal((await hostWs.take(type('input'))).event, 'move');
  assert.equal(hostWs.messages.filter(type('input.reset')).length, 1, 'A detached resume sent a second reset');
  const [record] = audits(f, 'session_resumed');
  const detail = JSON.parse(record);
  assert.equal(detail.sessionId, id); assert.equal(detail.side, 'client'); assert.equal(detail.reason, 'client_disconnected'); assert.ok(detail.gapMs >= 0);
  const everything = JSON.stringify(f.store.db.prepare('SELECT * FROM audit_events').all());
  assert.equal(everything.includes(first.token) || everything.includes(resumed.token), false, 'A resume token reached the audit log');
});

// A socket whose broker messages never arrive as far as the broker can tell: it answers no WebSocket ping.
const unheard = { autoPong: false };

test('A resume token is spent once the next one arrived, and bound to the account; only a token the broker never gave ends the session', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const first = (await client.take(type('session.resume.token'))).token;
  // Another account cannot use the URL, with or without the token.
  await assert.rejects(socket(url, 'Bearer ' + f.bobby, { 'X-Multitap-Resume': first }), error => error.status === 401);
  await hostWs.none(type('session.stop'));
  client.terminate(); await hostWs.take(type('input.reset'));
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': first });
  const second = (await back.take(type('session.resumed'))).token;
  back.json({ type: 'ping', id: 'here' }); await hostWs.take(type('ping'));
  back.terminate(); await hostWs.take(type('input.reset'));
  // The next token reached the client, so this is a late copy of an old attempt: the session still waits.
  await assert.rejects(socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': first }), error => error.status === 401);
  await hostWs.none(type('session.stop'));
  assert.equal(f.server.relay.sessions.has(id), true);
  const again = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': second });
  await again.take(type('session.resumed'));
  again.terminate(); await hostWs.take(type('input.reset'));
  await assert.rejects(socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': randomBytes(32).toString('base64url') }), error => error.status === 401);
  assert.equal((await hostWs.take(type('session.stop'))).reason, 'client_disconnected');
  assert.equal(f.server.relay.sessions.has(id), false);
});

test('resume-retry-v1: a resume whose answer never reached the client can be asked again with the same token', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000, heartbeatMs: 10000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const first = await client.take(type('session.resume.token'));
  assert.equal(first.retry, true);
  const ask = (token, options) => socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }, options);
  client.terminate(); await hostWs.take(type('input.reset'));
  // The path fails again right after each answer. The client speaks as soon as its socket is open, before
  // it can have the answer: that says nothing about the answer.
  const given = [];
  for (let n = 0; n < 3; n++) {
    const lost = await ask(first.token, unheard);
    given.push((await lost.take(type('session.resumed'))).token);
    lost.json({ type: 'ping', id: 'early' }); await hostWs.take(type('ping'));
    lost.terminate(); await hostWs.take(type('input.reset'));
  }
  // It may have received one of those answers after all, and the next may be lost without the broker
  // noticing: the old socket still looks open.
  const middle = await ask(given[1], unheard);
  await middle.take(type('session.resumed'));
  const gone = once(middle, 'close');
  const back = await ask(given[1]), newest = await back.take(type('session.resumed'));
  await gone;
  back.json({ type: 'ping', id: 'heard' }); await hostWs.take(type('ping'));
  const markers = received(back, []);
  hostWs.send(frame(true, 30));
  assert.deepEqual(await arrived(markers, 1), [30]);
  assert.equal(hostWs.messages.some(type('session.stop')), false);
  // Heard: every earlier token is spent. A late copy of an attempt (its bytes
  // were still on their way) is refused and the connected client stays.
  for (const late of [first.token, ...given]) await assert.rejects(ask(late), error => error.status === 401);
  assert.equal(back.readyState, WebSocket.OPEN); assert.equal(f.server.relay.sessions.has(id), true);
  hostWs.send(frame(false, 31));
  assert.deepEqual(await arrived(markers, 2), [30, 31]);
  await hostWs.none(type('session.stop'));
  // So is one that comes while the client is away again: the newest one still resumes.
  back.terminate(); await hostWs.take(type('input.reset'));
  for (const late of [first.token, ...given]) await assert.rejects(ask(late), error => error.status === 401);
  const again = await ask(newest.token); await again.take(type('session.resumed'));
  assert.equal(hostWs.messages.some(type('session.stop')), false);
});

test('resume-retry-v1: a client that asks with a later token has gone on from the earlier ones', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000, heartbeatMs: 10000 });
  const hostWs = await host(f), { url, client } = await streaming(f, hostWs);
  const first = (await client.take(type('session.resume.token'))).token;
  const ask = token => socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }, unheard);
  client.terminate(); await hostWs.take(type('input.reset'));
  const lost = await ask(first), second = (await lost.take(type('session.resumed'))).token;
  const back = await ask(second); await back.take(type('session.resumed'));
  // A late copy of the first attempt does not take the stream from the socket that is there.
  await assert.rejects(ask(first), error => error.status === 401);
  back.json({ type: 'ping', id: 'still' }); await hostWs.take(type('ping'));
  assert.equal(back.readyState, WebSocket.OPEN);
});

test('resume-retry-v1: a request that dies before the answer leaves the session waiting, and the kept tokens are bounded', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const token = (await client.take(type('session.resume.token'))).token;
  client.terminate(); await hostWs.take(type('input.reset'));
  // The request reaches the broker and its connection is gone before the upgrade.
  let cut = 0; const kill = (_req, peer) => { cut++; peer.destroy(); };
  f.server.prependListener('upgrade', kill);
  for (let n = 0; n < 2; n++) await assert.rejects(socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }));
  f.server.off('upgrade', kill);
  assert.equal(cut, 2);
  await hostWs.none(type('session.stop'));
  for (let n = 0; n < 40; n++) {
    const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }, unheard);
    back.terminate(); await hostWs.take(type('input.reset'));
  }
  const { open, spent } = f.server.relay.sessions.get(id).resumeTokens;
  assert.equal(open.length, 32); assert.equal(spent.length, 0);
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed'));
  back.json({ type: 'ping', id: 'heard' }); await hostWs.take(type('ping'));
  const after = f.server.relay.sessions.get(id).resumeTokens;
  assert.equal(after.open.length, 1); assert.equal(after.spent.length, 31);
});

test('An unresumed client ends with its own reason after the grace window', async t => {
  const f = await fixture(t, { resumeGraceMs: 300 });
  const hostWs = await host(f), { id, client } = await streaming(f, hostWs);
  await client.take(type('session.resume.token'));
  client.terminate(); await hostWs.take(type('input.reset'));
  const started = Date.now(), stop = await hostWs.take(type('session.stop'));
  assert.equal(stop.reason, 'client_disconnected'); assert.ok(Date.now() - started >= 200, 'The session did not wait');
  const expired = JSON.parse(audits(f, 'session_resume_expired')[0]);
  assert.equal(expired.sessionId, id); assert.equal(expired.side, 'client');
});

test('A deliberate close, a client that did not ask and a loss during a resize end the session at once', async t => {
  const f = await fixture(t, { resumeGraceMs: 5000 });
  const hostWs = await host(f);
  const closing = await streaming(f, hostWs);
  closing.client.close(1000);
  assert.equal((await hostWs.take(type('session.stop'), 1000)).reason, 'client_disconnected');
  for (let n = 0; n < 50 && f.server.relay.sessions.size; n++) await delay(20);
  const released = await streaming(f, hostWs, { resume: false });
  released.client.terminate();
  assert.equal((await hostWs.take(type('session.stop'), 1000)).reason, 'client_disconnected');
  for (let n = 0; n < 50 && f.server.relay.sessions.size; n++) await delay(20);
  hostWs.close(); await once(hostWs, 'close');
  // A resize in flight has no stable picture to come back to.
  const resizing = await host(f, { ...serviceCapabilities, dynamicResolution: true, resizeProtocol: 'epoch-v1', monitors: [{ id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }, { width: 1280, height: 720, refreshRate: 60 }] }] });
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', resizeProtocol: 'epoch-v1', sessionResumeProtocol: 'session-resume-v1' } });
  const client = await socket(f.wsUrl('/api/v1/sessions/' + connection.body.sessionId), 'Bearer ' + f.alice);
  await resizing.take(type('session.start'));
  resizing.json({ ...streamInfo, epoch: 0 }); await client.take(type('stream.info'));
  client.json({ type: 'stream.resize', width: 1280, height: 720, fps: 60, monitor: '0', requestId: 'r1' });
  await resizing.take(type('stream.resize'));
  client.terminate();
  assert.equal((await resizing.take(type('session.stop'), 1000)).reason, 'client_disconnected');
});

test('A client whose old socket the broker still holds replaces it on resume', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 });
  const hostWs = await host(f), { url, client } = await streaming(f, hostWs);
  const token = (await client.take(type('session.resume.token'))).token;
  const oldClosed = once(client, 'close');
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed'));
  await oldClosed;
  await hostWs.take(type('stream.keyframe'));
  await hostWs.none(type('session.stop'));
  const markers = received(back, []);
  hostWs.send(frame(true, 20));
  assert.deepEqual(await arrived(markers, 1), [20]);
});

test('A silent client replacement releases held keys exactly once before new input', async t => {
  const f = await fixture(t, { heartbeatMs: 10000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const token = (await client.take(type('session.resume.token'))).token;
  const session = f.server.relay.sessions.get(id), retired = session.ws;
  const key = (vk, down) => ({ type: 'input', event: 'key', vk, scan: 0, down, extended: false });
  const ctrl = key(17, true);
  client.json(ctrl);
  assert.deepEqual(await hostWs.take(type('input')), ctrl);

  // Neither another assigned account nor an invalid bearer can replace/reset
  // this controller or spend its resume token.
  for (const bearer of [f.bobby, randomBytes(32).toString('base64url')])
    await assert.rejects(socket(url, 'Bearer ' + bearer, { 'X-Multitap-Resume': token }), error => error.status === 401);
  client.json({ type: 'ping', id: 'auth-denied' });
  await hostWs.take(value => value.type === 'ping' && value.id === 'auth-denied');
  assert.equal(session.ws, retired);
  assert.equal(hostWs.messages.filter(type('input.reset')).length, 0);

  const oldClosed = once(client, 'close');
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed')); await oldClosed;
  await hostWs.take(type('stream.keyframe'));
  hostWs.send(frame(true, 20)); await back.take(Buffer.isBuffer);
  // Model an already-buffered message from ws after the old controller retired.
  retired.emit('message', Buffer.from(JSON.stringify(key(66, true))), false);
  back.json(key(65, true)); back.json(key(65, false));
  back.json({ type: 'ping', id: 'replacement-input' });
  await hostWs.take(value => value.type === 'ping' && value.id === 'replacement-input');
  const controls = hostWs.messages.filter(value => value.type === 'input' || value.type === 'input.reset');
  assert.deepEqual(controls, [ctrl, { type: 'input.reset', sessionId: id }, key(65, true), key(65, false)]);
  const held = new Set();
  for (const value of controls) {
    if (value.type === 'input.reset') held.clear();
    else if (value.down) held.add(value.vk); else held.delete(value.vk);
  }
  assert.equal(held.size, 0, 'Ctrl stayed pressed without a key-up from the lost client');
  assert.equal(session.ws.readyState, WebSocket.OPEN);
  assert.equal(hostWs.messages.some(type('session.stop')), false);
});

test('A failed replacement reset cannot attach a client after losing its Host', async t => {
  const f = await fixture(t, { heartbeatMs: 10000 });
  const hostWs = await host(f), { id, url, client } = await streaming(f, hostWs);
  const token = (await client.take(type('session.resume.token'))).token;
  const session = f.server.relay.sessions.get(id);
  // Exercise the production bounded-send failure deterministically, without
  // flooding the network or depending on an operating-system queue size.
  Object.defineProperty(session.host.ws, 'bufferedAmount', { get: () => 0x7fffffff });
  const back = new WebSocket(url, { headers: { Authorization: 'Bearer ' + f.alice, 'X-Multitap-Resume': token } });
  const closed = once(back, 'close');
  await once(back, 'open');
  const [code, reason] = await closed;
  assert.equal(code, 1008); assert.equal(reason.toString(), 'resume_refused');
  assert.equal(f.server.relay.sessions.has(id), false);
  assert.equal(session.ws, null, 'An orphan replacement became the current controller');
});

test('A heartbeat timeout detaches the client instead of ending the stream', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 }); // heartbeatMs 200
  const hostWs = await host(f), { url, client } = await streaming(f, hostWs, { resume: true });
  const token = (await client.take(type('session.resume.token'))).token;
  // A silent peer: answers no ping (a stalled path).
  client._socket.pause(); client.pong = () => {};
  await hostWs.take(type('input.reset'), 3000);
  await hostWs.none(type('session.stop'));
  client.terminate();
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed'));
  assert.equal(JSON.parse(audits(f, 'session_resumed')[0]).reason, 'client_timeout');
});

test('Cursor shapes sent while the client was away reach it on resume', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000 });
  const hostWs = await host(f, { ...serviceCapabilities, cursorProtocol: 'cursor-v1' });
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', cursorProtocol: 'cursor-v1', sessionResumeProtocol: 'session-resume-v1' } });
  const url = f.wsUrl('/api/v1/sessions/' + connection.body.sessionId);
  const client = await socket(url, 'Bearer ' + f.alice);
  await hostWs.take(type('session.start'));
  hostWs.json(streamInfo); await client.take(type('stream.info'));
  hostWs.send(frame(true, 1)); await client.take(Buffer.isBuffer);
  const token = (await client.take(type('session.resume.token'))).token;
  client.terminate(); await hostWs.take(type('input.reset'));
  // A 1x1 monochrome shape (id 7), then a visible state on it.
  const shape = Buffer.alloc(12 + 16 + 8); shape[0] = 3; shape[12] = 1; shape[13] = 2; shape.writeUInt32LE(7, 16); shape.writeUInt16LE(1, 20); shape.writeUInt16LE(1, 22);
  const state = Buffer.alloc(12 + 16); state[0] = 3; state[12] = 2; state[13] = 1; state.writeUInt32LE(7, 16);
  hostWs.send(shape); hostWs.send(state);
  await delay(100);
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed'));
  const cursor = value => Buffer.isBuffer(value) && value[0] === 3;
  const records = [(await back.take(cursor))[12], (await back.take(cursor))[12]];
  assert.deepEqual(records, [1, 2], 'The shape and state of the absence were not replayed in order');
});

test('What a lost socket took with it is sent again: shapes, the last state and the picture size; what arrived is not', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000, heartbeatMs: 10000 });
  const monitors = [{ id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }] }];
  const sized = { resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', viewportEncoderLimitsProtocol: 'separate-v1', streamSizeProtocol: 'stream-size-v1' };
  const hostWs = await host(f, { ...serviceCapabilities, ...sized, virtualDisplayReady: true, dynamicResolution: true, viewportProvisioning: true, virtualMonitorControl: true, cursorProtocol: 'cursor-v1', monitors });
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', ...sized, cursorProtocol: 'cursor-v1', sessionResumeProtocol: 'session-resume-v1',
    options: { maxWidth: 3840, maxHeight: 3840, fps: 60, bitrate: 8000000, audio: false, monitor: '0' }, initialViewport: { monitor: '0', fps: 60, width: 1920, height: 1080 },
    decoderLimits: { maxWidth: 3840, maxHeight: 3840, maxPixels: 8294400, maxPixelRate: 0 } } });
  assert.equal(connection.status, 200, JSON.stringify(connection.body));
  const id = connection.body.sessionId, url = f.wsUrl('/api/v1/sessions/' + id), session = f.server.relay.sessions.get(id);
  const ask = (token, options) => socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }, options);
  const client = await socket(url, 'Bearer ' + f.alice, {}, unheard);
  await hostWs.take(type('session.start'));
  const size = width => ({ ...streamInfo, ...connection.body.initialViewport, width, height: width * 9 / 16, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60 });
  const epoch = connection.body.initialViewport.epoch, key = frame(true, 1); key.writeUInt16LE(epoch, 2);
  hostWs.json(size(1920)); await client.take(type('stream.info'));
  hostWs.send(key); await client.take(Buffer.isBuffer);
  const token = (await client.take(type('session.resume.token'))).token;
  const shape = n => { const b = Buffer.alloc(12 + 16 + 8); b[0] = 3; b.writeUInt16LE(epoch, 2); b[12] = 1; b[13] = 2; b.writeUInt32LE(n, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(1, 22); return b; };
  // With a position: a program put the pointer somewhere. Sent again it would put it there again.
  const state = n => { const b = Buffer.alloc(12 + 16); b[0] = 3; b.writeUInt16LE(epoch, 2); b[12] = 2; b[13] = 3; b.writeUInt32LE(n, 16); b.writeInt32LE(700, 20); b.writeInt32LE(500, 24); return b; };
  const cursor = value => Buffer.isBuffer(value) && value[0] === 3;
  // The socket looks open to the broker, and nothing on it arrives any more.
  hostWs.send(shape(7)); hostWs.send(state(7)); hostWs.json(size(960));
  for (let n = 0; n < 100 && !session.unproven.info; n++) await delay(10);
  const replayed = async ws => {
    const found = []; await ws.take(type('session.resumed'));
    await delay(150);
    for (const value of ws.messages) if (cursor(value)) { found.push([value[12], value.readUInt32LE(16)]); if (value[12] === 2) assert.deepEqual([...value.subarray(13, 14), value.readInt32LE(20), value.readInt32LE(24)], [1, 0, 0]); } else if (value.type === 'stream.info') found.push(value.width);
    return found;
  };
  const lost = await ask(token, unheard);
  assert.deepEqual(await replayed(lost), [960, [1, 7], [2, 7]]);
  // That answer is lost as well, and a shape more, sent while this socket looked open.
  hostWs.send(shape(8)); hostWs.send(state(8)); await lost.take(value => cursor(value) && value[12] === 2 && value.readUInt32LE(16) === 8);
  const back = await ask(token);
  assert.deepEqual(await replayed(back), [960, [1, 7], [1, 8], [2, 8]]);
  // This one answered: the broker keeps nothing of it, and the next resume sends nothing again.
  assert.equal(session.unproven.info, null); assert.equal(session.unproven.state, null); assert.equal(session.unproven.shapeBytes, 0);
  const next = back.messages.find(type('session.resumed')).token;
  back.terminate(); await hostWs.take(type('input.reset'));
  assert.deepEqual(await replayed(await ask(next)), []);
});

test('A shape and the state that shows it are asked about at once, not at the next heartbeat', async t => {
  const f = await fixture(t, { heartbeatMs: 10000 });
  const hostWs = await host(f, { ...serviceCapabilities, cursorProtocol: 'cursor-v1' });
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', cursorProtocol: 'cursor-v1', sessionResumeProtocol: 'session-resume-v1' } });
  const client = await socket(f.wsUrl('/api/v1/sessions/' + connection.body.sessionId), 'Bearer ' + f.alice), session = f.server.relay.sessions.get(connection.body.sessionId);
  await hostWs.take(type('session.start'));
  const shape = Buffer.alloc(12 + 16 + 8); shape[0] = 3; shape[12] = 1; shape[13] = 2; shape.writeUInt32LE(7, 16); shape.writeUInt16LE(1, 20); shape.writeUInt16LE(1, 22);
  const state = Buffer.alloc(12 + 16); state[0] = 3; state[12] = 2; state[13] = 1; state.writeUInt32LE(7, 16);
  hostWs.json(streamInfo); hostWs.send(frame(true)); hostWs.send(shape); hostWs.send(state);
  const cursor = value => Buffer.isBuffer(value) && value[0] === 3;
  await client.take(cursor); await client.take(cursor);
  for (let n = 0; n < 100 && session.unproven.state; n++) await delay(10);
  assert.equal(session.unproven.shapes.length, 0); assert.equal(session.unproven.state, null);
});

test('The heartbeat tells what arrived later on the same socket', async t => {
  const f = await fixture(t); // heartbeatMs 200
  const hostWs = await host(f, { ...serviceCapabilities, cursorProtocol: 'cursor-v1' });
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', cursorProtocol: 'cursor-v1', sessionResumeProtocol: 'session-resume-v1' } });
  const client = await socket(f.wsUrl('/api/v1/sessions/' + connection.body.sessionId), 'Bearer ' + f.alice), session = f.server.relay.sessions.get(connection.body.sessionId);
  await hostWs.take(type('session.start'));
  const shape = Buffer.alloc(12 + 16 + 8); shape[0] = 3; shape[12] = 1; shape[13] = 2; shape.writeUInt32LE(7, 16); shape.writeUInt16LE(1, 20); shape.writeUInt16LE(1, 22);
  hostWs.json(streamInfo); hostWs.send(shape); await client.take(Buffer.isBuffer);
  assert.equal(session.unproven.shapes.length, 1);
  for (let n = 0; n < 100 && session.unproven.shapes.length; n++) await delay(20);
  assert.equal(session.unproven.shapes.length, 0); assert.equal(session.unproven.shapeBytes, 0);
  assert.equal(client.readyState, WebSocket.OPEN);
});

test('host-resume-v1: a lost Host channel keeps the session; the returning Host resumes it and the client continues', async t => {
  const f = await fixture(t, { hostResumeGraceMs: 3000 });
  const first = await host(f, resumeCapabilities), { id, client } = await streaming(f, first);
  await client.take(type('session.resume.token'));
  first.terminate();
  assert.deepEqual(await client.take(type('session.resuming')), { type: 'session.resuming', sessionId: id });
  await client.none(type('session.ended'));
  // While the Host is away the client's input has nowhere to go; it is not an error.
  client.json({ type: 'input', event: 'move', x: .5, y: .5 });
  const second = await host(f, resumeCapabilities);
  second.json({ type: 'host.session.resume', sessions: [id] });
  assert.deepEqual(await second.take(type('host.session.resumed')), { type: 'host.session.resumed', sessionId: id });
  assert.equal((await second.take(type('stream.keyframe'))).sessionId, id);
  assert.deepEqual(await client.take(type('session.resumed')), { type: 'session.resumed', sessionId: id });
  const markers = received(client, []);
  second.send(frame(false, 30)); second.send(frame(true, 31)); second.send(frame(false, 32));
  assert.deepEqual(await arrived(markers, 2), [31, 32]);
  client.json({ type: 'input', event: 'move', x: .25, y: .25 });
  assert.equal((await second.take(type('input'))).x, .25);
  const record = JSON.parse(audits(f, 'session_resumed')[0]);
  assert.equal(record.side, 'host'); assert.equal(record.reason, 'host_disconnected');
});

test('A message that meets a closing Host line says disconnected, one that fills the queue says the Host fell behind', async t => {
  const f = await fixture(t, { hostResumeGraceMs: 3000 });
  let hostWs = await host(f, resumeCapabilities); const { id, client } = await streaming(f, hostWs), { relay } = f.server;
  const meets = async prepare => {
    const session = relay.sessions.get(id); prepare(session.host.ws); session.keyFrameRequestedAt = 0; relay.requestKeyFrame(session); await client.take(type('session.resuming'), 3000);
    hostWs = await host(f, resumeCapabilities); hostWs.json({ type: 'host.session.resume', sessions: [id] }); await client.take(type('session.resumed'), 3000);
    return JSON.parse(audits(f, 'session_resumed').at(-1)).reason;
  };
  assert.equal(await meets(ws => ws.close(1001)), 'host_disconnected');
  assert.equal(await meets(ws => Object.defineProperty(ws, 'bufferedAmount', { get: () => 2 ** 40 })), 'host_backpressure');
});

test('What the client let go of while the Host was away does not stay pressed there; what it still holds goes on', async t => {
  const key = (vk, down) => ({ type: 'input', event: 'key', vk, scan: 30, down, extended: false }), button = down => ({ type: 'input', event: 'button', button: 'left', down, x: .5, y: .5 });
  const f = await fixture(t, { hostResumeGraceMs: 3000, resumeGraceMs: 3000 });
  let hostWs = await host(f, resumeCapabilities); const { id, url, client } = await streaming(f, hostWs), session = f.server.relay.sessions.get(id);
  const token = (await client.take(type('session.resume.token'))).token;
  // The Host's line breaks, `meanwhile` happens, and the Host is back. Did it have to let go?
  const away = async (viewer, meanwhile) => {
    hostWs.terminate(); await viewer.take(type('session.resuming'), 3000); await meanwhile?.();
    hostWs = await host(f, resumeCapabilities); hostWs.json({ type: 'host.session.resume', sessions: [id] }); await hostWs.take(type('host.session.resumed'));
    await hostWs.take(type('stream.keyframe')); await delay(80); return hostWs.messages.filter(type('input.reset')).length;
  };
  // A drag: the button went down before and stays down. Moves and presses meanwhile are lost, nothing else is.
  client.json(button(true)); await hostWs.take(type('input'));
  assert.equal(await away(client, async () => { client.json({ type: 'input', event: 'move', x: .6, y: .6 }); client.json(key(65, true)); await delay(50); }), 0);
  // Let go of while nothing passes it on: on the channel, and in the form that also goes over UDP.
  assert.equal(await away(client, async () => { client.json(button(false)); await delay(50); }), 1);
  assert.equal(await away(client, async () => { client.json({ type: 'input.direct', protocol: 'udp-direct-v1', sequence: 1, epoch: 0, input: key(65, false) }); await delay(50); }), 1);
  // That reset itself may be lost as well: one more when the line breaks right after it, none long after.
  assert.equal(await away(client), 1); session.releasedAt = Date.now() - 5000; assert.equal(await away(client), 0);
  // Let go of just before: the line may have taken it along.
  client.json(key(65, true)); client.json(key(65, false)); await hostWs.take(value => value.down === false); assert.equal(await away(client), 1);
  // A Host whose queue is full takes no reset: the client waits on, and it goes to the next one.
  const { relay } = f.server, { send } = relay; relay.send = (ws, value, ...rest) => value?.type === 'input.reset' ? false : send.call(relay, ws, value, ...rest);
  hostWs.terminate(); await client.take(type('session.resuming'), 3000); client.json(key(65, false)); await delay(50);
  client.messages.length = 0; const full = await host(f, resumeCapabilities); full.json({ type: 'host.session.resume', sessions: [id] }); await once(full, 'close');
  assert.equal(client.messages.some(type('session.resumed')), false); relay.send = send;
  hostWs = await host(f, resumeCapabilities); hostWs.json({ type: 'host.session.resume', sessions: [id] }); await hostWs.take(type('input.reset')); await client.take(type('session.resumed'));
  // The client's own line breaks too, and it is the first to come back.
  let back; assert.equal(await away(client, async () => { client.terminate(); back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token }); t.after(() => back.terminate()); await back.take(type('session.resumed')); await back.take(type('session.resuming')); }), 1);
});

test('What the client lets go of while the Host\'s line is closing, its close not handled yet, does not stay pressed either', async t => {
  const key = (vk, down) => ({ type: 'input', event: 'key', vk, scan: 30, down, extended: false });
  const f = await fixture(t, { hostResumeGraceMs: 3000, resumeGraceMs: 3000 });
  let hostWs = await host(f, resumeCapabilities); const { id, client } = await streaming(f, hostWs), { relay } = f.server, session = relay.sessions.get(id);
  client.json(key(65, true)); await hostWs.take(type('input'));
  // Nothing was let go of lately.
  session.releasedAt = Date.now() - 5000;
  const line = session.host.ws;
  Object.defineProperty(line, 'readyState', { get: () => WebSocket.CLOSING, configurable: true });
  client.json(key(65, false)); await delay(60);
  delete line.readyState;
  assert.ok(relay.sessions.get(id) === session);
  hostWs.terminate(); await client.take(type('session.resuming'), 3000);
  hostWs = await host(f, resumeCapabilities); hostWs.json({ type: 'host.session.resume', sessions: [id] });
  await hostWs.take(type('input.reset')); await hostWs.take(type('host.session.resumed'));
});

test('What a closing Host line still delivers does not end the session as a revoked Host', async t => {
  const f = await fixture(t, { hostResumeGraceMs: 3000 });
  let hostWs = await host(f, resumeCapabilities); const { id, client } = await streaming(f, hostWs), { relay } = f.server, session = relay.sessions.get(id);
  const line = session.host.ws;
  Object.defineProperty(line, 'readyState', { get: () => WebSocket.CLOSING, configurable: true });
  line.emit('message', Buffer.from('{"type":"host.heartbeat"}'), false);
  delete line.readyState;
  await client.take(type('session.resuming'), 3000);
  assert.ok(relay.sessions.get(id) === session);
  hostWs = await host(f, resumeCapabilities); hostWs.json({ type: 'host.session.resume', sessions: [id] }); await client.take(type('session.resumed'), 3000);
  assert.equal(JSON.parse(audits(f, 'session_resumed').at(-1)).reason, 'host_disconnected');
});

test('A Host that returns without the session, closes deliberately, cannot resume or misses the window ends it', async t => {
  {
    const f = await fixture(t, { hostResumeGraceMs: 3000 });
    const first = await host(f, resumeCapabilities), { id, client } = await streaming(f, first);
    first.terminate(); await client.take(type('session.resuming'));
    const second = await host(f, { ...resumeCapabilities, sessionStopProtocol: 'stop-v1' });
    second.json({ type: 'host.session.resume', sessions: [] });
    assert.equal((await client.take(type('session.ended'))).reason, 'host_disconnected');
    assert.equal(f.server.relay.sessions.has(id), false);
    // A stream kept for a session this broker no longer has is stopped on the
    // Host through stop-v1, and the next session waits for that cleanup.
    second.json({ type: 'host.session.resume', sessions: [id] });
    const stop = await second.take(type('session.stop'));
    assert.equal(stop.sessionId, id); assert.equal(stop.reason, 'resume_refused'); assert.equal(stop.sessionStopProtocol, 'stop-v1'); assert.match(stop.stopRequestId, /^[0-9a-f-]{36}$/);
    assert.equal((await f.call('/desktops', { token: f.alice })).body.desktops[0].sessionCleanup.pending, true);
    assert.equal((await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream' } })).body.error.code, 'session_cleanup_pending');
  }
  {
    const f = await fixture(t, { hostResumeGraceMs: 1000 });
    const first = await host(f, resumeCapabilities), { client } = await streaming(f, first);
    first.terminate(); await client.take(type('session.resuming'));
    const second = await host(f, resumeCapabilities);
    second.json({ type: 'host.session.resume', sessions: ['00000000-0000-0000-0000-00000000000z'] });
    await once(second, 'close'); // a malformed offer is a protocol error
    assert.equal((await client.take(type('session.ended'))).reason, 'host_disconnected');
  }
  {
    const f = await fixture(t, { hostResumeGraceMs: 3000 });
    const first = await host(f, resumeCapabilities), { client } = await streaming(f, first);
    first.json({ type: 'host.closing', reason: 'service_stopping' });
    assert.deepEqual(await client.take(type('session.ended'), 1000), { type: 'session.ended', reason: 'host_disconnected', detail: 'host_service_stopping' });
  }
  {
    const f = await fixture(t, { hostResumeGraceMs: 3000 });
    const first = await host(f), { client } = await streaming(f, first); // released Host: no host-resume-v1
    first.terminate();
    assert.equal((await client.take(type('session.ended'), 1000)).reason, 'host_disconnected');
  }
  {
    const f = await fixture(t, { hostResumeGraceMs: 300 });
    const first = await host(f, resumeCapabilities), { client } = await streaming(f, first);
    first.terminate(); await client.take(type('session.resuming'));
    assert.equal((await client.take(type('session.ended'))).reason, 'host_disconnected');
    assert.equal(JSON.parse(audits(f, 'session_resume_expired')[0]).side, 'host');
  }
});

test('The client can resume while its session waits for the Host', async t => {
  const f = await fixture(t, { resumeGraceMs: 3000, hostResumeGraceMs: 3000 });
  const first = await host(f, resumeCapabilities), { id, url, client } = await streaming(f, first);
  const token = (await client.take(type('session.resume.token'))).token;
  first.terminate(); await client.take(type('session.resuming'));
  client.terminate();
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  await back.take(type('session.resumed'));
  await back.take(type('session.resuming'));
  assert.deepEqual(audits(f, 'session_resumed').map(row => JSON.parse(row).side), ['client']);
  const second = await host(f, resumeCapabilities);
  second.json({ type: 'host.session.resume', sessions: [id] });
  await second.take(type('stream.keyframe'));
  await back.take(type('session.resumed'));
});

// ------------------------------------------------------------------ #43 transport
test('Relay WebSockets refuse permessage-deflate and run without Nagle on every hop the broker owns', async t => {
  const delayed = new Set(), original = Socket.prototype.setNoDelay;
  Socket.prototype.setNoDelay = function (noDelay = true) { if (noDelay) delayed.add(this); else delayed.delete(this); return original.call(this, noDelay); };
  t.after(() => { Socket.prototype.setNoDelay = original; });
  const f = await fixture(t);
  const hostWs = await socket(f.wsUrl('/api/v1/hosts/channel'), 'Host ' + f.hostToken, {}, { perMessageDeflate: true });
  hostWs.json({ type: 'host.capabilities', capabilities: serviceCapabilities }); await hostWs.take(type('host.capabilities.ack'));
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream' } });
  const client = await socket(f.wsUrl('/api/v1/sessions/' + connection.body.sessionId), 'Bearer ' + f.alice, {}, { perMessageDeflate: true });
  await hostWs.take(type('session.start'));
  assert.equal(hostWs.extensions, '', 'The Host channel negotiated compression');
  assert.equal(client.extensions, '', 'The client session negotiated compression');
  const session = f.server.relay.sessions.get(connection.body.sessionId), hostRecord = f.server.relay.hosts.get('pve-170');
  assert.ok(delayed.has(session.ws._socket), 'Nagle is on for the client session socket');
  assert.ok(delayed.has(hostRecord.ws._socket), 'Nagle is on for the Host channel socket');
});

test('gamepad-v1: a Host hold forgets the kept rumble, and a client that went away during it has its pads set neutral when the Host is back', async t => {
  // A rumble the game stops while the Host is away never reaches the broker: replaying the kept level to a resuming
  // client would make its pad vibrate without end. And the input.reset of a client that left during the hold could
  // not be sent then.
  const f = await fixture(t, { hostResumeGraceMs: 3000, resumeGraceMs: 3000 });
  const padCapabilities = { ...resumeCapabilities, gamepadProtocol: 'gamepad-v1' };
  const first = await host(f, padCapabilities);
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', sessionResumeProtocol: 'session-resume-v1', gamepadProtocol: 'gamepad-v1' } });
  assert.equal(connection.status, 200, JSON.stringify(connection.body)); assert.equal(connection.body.gamepadProtocol, 'gamepad-v1');
  const id = connection.body.sessionId, url = f.wsUrl('/api/v1/sessions/' + id);
  const client = await socket(url, 'Bearer ' + f.alice);
  await first.take(type('session.start'));
  first.json(streamInfo); await client.take(type('stream.info'));
  first.send(frame(true, 1)); await client.take(Buffer.isBuffer);
  const token = (await client.take(type('session.resume.token'))).token;
  client.json({ type: 'gamepad.state', pad: 0, buttons: 0x1000, lt: 0, rt: 255, lx: 0, ly: 0, rx: 0, ry: 0 });
  await first.take(type('gamepad.state'));
  first.json({ type: 'gamepad.rumble', sessionId: id, pad: 0, low: 255, high: 255 });
  assert.equal((await client.take(type('gamepad.rumble'))).low, 255);
  first.terminate();
  await client.take(type('session.resuming'));
  client.terminate();                               // the client goes away during the Host's hold
  await delay(100);
  const second = await host(f, padCapabilities);
  second.json({ type: 'host.session.resume', sessions: [id] });
  await second.take(type('host.session.resumed'));
  assert.deepEqual(await second.take(type('input.reset')), { type: 'input.reset', sessionId: id });
  assert.deepEqual(await second.take(type('gamepad.state')), { type: 'gamepad.state', pad: 0, buttons: 0, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0, sessionId: id });
  const back = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
  t.after(() => back.terminate());
  await back.take(type('session.resumed'));
  await back.none(type('gamepad.rumble'));
});

// Exercise more than one loss on the same session. The extended run uses
// real loopback sockets and timers. Its pictures and input endpoints are
// simulated, so the timings stop at the receiving socket, not at a screen.
const extendedResume = process.env.MULTITAP_RESUME_STRESS === '1';
for (const side of ['client', 'host', 'both']) {
  test('Repeated stream recovery on loopback: ' + side, { timeout: extendedResume ? 110000 : 15000 }, async t => {
    const rounds = extendedResume ? 20 : 2;
    const outageMs = extendedResume ? 3000 : 40;
    const f = await fixture(t);
    let sender = await host(f, resumeCapabilities);
    const session = await streaming(f, sender);
    let receiver = session.client;
    let token = (await receiver.take(type('session.resume.token'))).token;
    const { id, url } = session;
    const original = f.server.relay.sessions.get(id);
    assert.ok(original);
    const timings = [];
    for (let n = 1; n <= rounds; n++) {
      if (side !== 'client') {
        sender.terminate();
        assert.equal((await receiver.take(type('session.resuming'))).sessionId, id);
        receiver.json({ type: 'input', event: 'move', x: .75, y: .75 });
      }
      if (side !== 'host') {
        receiver.terminate();
        if (side === 'client') assert.equal((await sender.take(type('input.reset'))).sessionId, id);
      }
      await delay(outageMs);
      const start = performance.now();
      if (side !== 'host') {
        receiver = await socket(url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token });
        const message = await receiver.take(type('session.resumed'));
        assert.equal(message.sessionId, id);
        assert.ok(tokenPattern.test(message.token) && message.token !== token, 'Missing token rotation');
        token = message.token;
        if (side === 'both') assert.equal((await receiver.take(type('session.resuming'))).sessionId, id);
      }
      if (side !== 'client') {
        sender = await host(f, resumeCapabilities);
        sender.json({ type: 'host.session.resume', sessions: [id] });
        assert.equal((await sender.take(type('host.session.resumed'))).sessionId, id);
        assert.equal((await receiver.take(type('session.resumed'))).sessionId, id);
      }
      assert.equal((await sender.take(type('stream.keyframe'))).sessionId, id);
      const acceptedMs = performance.now() - start;
      sender.send(frame(false, 2)); // stale dependent picture must not be delivered
      sender.send(frame(true, 2 * n + 1));
      assert.equal((await receiver.take(Buffer.isBuffer))[12], 2 * n + 1);
      const pictureMs = performance.now() - start;
      receiver.json({ type: 'input', event: 'move', x: .25, y: .25 });
      const input = await sender.take(type('input'));
      assert.equal(input.event, 'move');
      assert.equal(input.x, .25, 'Replayed input from before the Host returned');
      const inputMs = performance.now() - start;
      assert.equal(f.server.relay.sessions.size, 1);
      assert.ok(f.server.relay.sessions.get(id) === original, 'A resume created a second session');
      assert.equal(sender.messages.filter(type('session.start')).length, side === 'client' ? 1 : 0);
      if (side === 'client') assert.equal(sender.messages.filter(type('input.reset')).length, n);
      timings.push({ acceptedMs, pictureMs, inputMs });
    }
    if (extendedResume) {
      const stats = key => {
        const values = timings.map(item => item[key]).sort((a, b) => a - b);
        return { p50: values[Math.ceil(rounds * .5) - 1], p95: values[Math.ceil(rounds * .95) - 1], max: values.at(-1) };
      };
      const result = { side, rounds, outageMs, accepted: stats('acceptedMs'), picture: stats('pictureMs'), input: stats('inputMs') };
      t.diagnostic(JSON.stringify(result));
      assert.ok(result.picture.p95 <= 5000);
    }
  });
}

test('host-resume-v1: the client\'s own stop while the Host is away keeps its reason', async t => {
  for (const [message, reason] of [[{ type: 'session.stop', reason: 'client_failed' }, 'client_failed'], [{ type: 'session.stop' }, 'client_stopped']]) {
    const f = await fixture(t, { hostResumeGraceMs: 3000 });
    const first = await host(f, resumeCapabilities), { id, client } = await streaming(f, first);
    await client.take(type('session.resume.token'));
    first.terminate();
    await client.take(type('session.resuming'));
    client.json(message);
    assert.equal((await client.take(type('session.ended'))).reason, reason);
    assert.equal(f.store.db.prepare('SELECT end_reason FROM usage_connections WHERE session_id=?').get(id)?.end_reason, reason);
  }
});
