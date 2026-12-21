// host-redial-v1: a Host dials again while the broker still holds its earlier channel. The broker used to refuse
// every such dial (409) until its heartbeat noticed the dead channel, 10 to 30 s. Now the dial of the approved
// machine makes the broker ask the held channel at once; a channel that answers or says anything stays, a silent one
// gives way to the Host's next dial after hostRedialMs, and its sessions wait for the new channel (host-resume-v1).
// Real broker and WebSockets, fake Host and client. The heartbeat is set far away so that only this rule can act.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { clientCodes } from '../admin/js/labels.js';

const origin = 'https://host-redial-fixture.example';
const password = 'Host-redial-fixture-password!';
const machineUuid = '12345678-1234-1234-1234-123456789ad5';
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1' };
const named = { 'X-Multitap-Host-Machine': machineUuid.toUpperCase() };
const unheard = { autoPong: false }; // a peer that never answers a ping: the far end of a dead connection

async function fixture(t, relayOptions = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash });
  store.syncProxmox([{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-170');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  const proxmox = { machineIdentity: async () => ({ machineUuid }) };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 3600000, hostResumeGraceMs: 5000, ...relayOptions }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`;
  const sockets = [];
  t.after(async () => { for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  async function call(path, { method = 'GET', data, token, cookie, csrf } = {}) {
    const response = await fetch(base + '/api/v1' + path, { method,
      headers: { ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}) },
      body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json() };
  }
  const adminLogin = await fetch(base + '/api/v1/admin/login', { method: 'POST', headers: { 'Content-Type': 'application/json', Origin: origin }, body: JSON.stringify({ username: 'admin', password }) });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: (await adminLogin.json()).csrfToken };
  const alice = (await call('/auth/login', { method: 'POST', data: { username: 'alice', password } })).body.sessionToken;
  const code = (await call('/admin/desktops/pve-170/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '1.1.96' } });
  assert.equal(enrolled.status, 201);
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  // Opens a socket: resolves it when open, { status } when the upgrade is refused.
  function socket(url, authorization, headers = {}, options = {}) {
    return new Promise((resolve, reject) => {
      const ws = new WebSocket(url, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false, ...options });
      ws.once('error', error => { if (ws.readyState !== WebSocket.CLOSED) reject(error); });
      ws.once('unexpected-response', (request, response) => { resolve({ status: response.statusCode }); request.destroy(); });
      ws.once('open', () => {
        sockets.push(ws);
        const queue = [], waiters = [];
        ws.pings = 0; ws.on('ping', () => { ++ws.pings; });
        ws.on('message', (data, binary) => {
          const value = binary ? data : JSON.parse(data.toString('utf8'));
          const index = waiters.findIndex(waiter => waiter.predicate(value));
          if (index >= 0) { const waiter = waiters.splice(index, 1)[0]; clearTimeout(waiter.timer); waiter.resolve(value); } else queue.push(value);
        });
        ws.take = (predicate = () => true, ms = 2000) => {
          const index = queue.findIndex(predicate);
          if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]);
          return new Promise((done, fail) => { const waiter = { predicate, resolve: done, timer: setTimeout(() => fail(new Error('message_timeout')), ms) }; waiters.push(waiter); });
        };
        ws.none = async (predicate, ms = 300) => { await delay(ms); assert.equal(queue.some(predicate), false, 'An unexpected message arrived'); };
        ws.json = value => ws.send(JSON.stringify(value));
        resolve(ws);
      });
    });
  }
  // One dial of the Host's channel, as the Host sends it.
  const dial = (headers = named, options = {}) => socket(wsUrl('/api/v1/hosts/channel'), 'Host ' + enrolled.body.hostToken, { 'X-Multitap-Host-Protocol': 'capabilities-v1', ...headers }, options);
  async function host(headers = named, options = {}) {
    const ws = await dial(headers, options);
    assert.ok(ws.json, 'the Host channel opened: ' + JSON.stringify(ws));
    ws.json({ type: 'host.capabilities', capabilities });
    assert.equal((await ws.take(type('host.capabilities.ack'))).accepted, true);
    return ws;
  }
  // A streaming session that already showed its first picture.
  async function streaming(hostWs) {
    const connection = await call('/desktops/pve-170/connect', { method: 'POST', token: alice, data: { mode: 'stream', sessionResumeProtocol: 'session-resume-v1' } });
    assert.equal(connection.status, 200, JSON.stringify(connection.body));
    const client = await socket(wsUrl('/api/v1/sessions/' + connection.body.sessionId), 'Bearer ' + alice);
    const start = await hostWs.take(type('session.start'));
    hostWs.json(streamInfo);
    await client.take(type('stream.info'));
    hostWs.send(frame(true, 1));
    assert.equal((await client.take(Buffer.isBuffer))[12], 1);
    return { id: start.sessionId, client };
  }
  const closes = () => store.db.prepare("SELECT subject FROM audit_events WHERE event='host_channel_closed' ORDER BY id").all().map(row => row.subject);
  // When the broker last heard the Host on its channel (a pong or a heartbeat), as the desktop list tells it.
  const lastSeen = async () => Date.parse((await call('/desktops', { token: alice })).body.desktops[0].host.lastSeenAt);
  return { store, call, alice, dial, host, streaming, closes, lastSeen };
}
const type = name => value => !Buffer.isBuffer(value) && value.type === name;
const frame = (key, marker, size = 64) => { const bytes = Buffer.alloc(size); bytes[0] = 1; bytes[1] = key ? 1 : 0; bytes[12] = marker; return bytes; };
const closed = ws => new Promise(resolve => { if (ws.readyState === WebSocket.CLOSED) resolve(); else ws.once('close', resolve); });
// The same with a limit: a channel that wrongly stays open fails its test instead of holding the run.
const closedSoon = (ws, ms = 3000) => new Promise((resolve, reject) => { const timer = setTimeout(() => reject(new Error('the channel stayed open')), ms); closed(ws).then(() => { clearTimeout(timer); resolve(); }); });
async function until(check, what) { for (let n = 0; n < 150; n++) { if (await check()) return; await delay(20); } assert.fail('never happened: ' + what); }

test('A silent channel gives way to its Host\'s next dial after the wait, and its session goes on', async t => {
  const f = await fixture(t, { hostRedialMs: 150 });
  const first = await f.host(named, unheard), { id, client } = await f.streaming(first);
  await client.take(type('session.resume.token'));
  // The first dial is refused as before, and the broker asks the channel it holds.
  assert.deepEqual(await f.dial(), { status: 409 });
  await until(() => first.pings === 1, 'the held channel is asked');
  await client.none(type('session.resuming'), 50);
  assert.deepEqual(f.closes(), [], 'asking closes nothing');
  await delay(250);
  // Nothing was heard since: the next dial takes the channel.
  const second = await f.host();
  await closedSoon(first);
  assert.equal(first.pings, 1);
  assert.deepEqual(f.closes(), ['pve-170:host_disconnected:host_redial:0'], 'recorded apart from a Host that fell silent (host_timeout)');
  assert.deepEqual(await client.take(type('session.resuming')), { type: 'session.resuming', sessionId: id });
  second.json({ type: 'host.session.resume', sessions: [id] });
  assert.deepEqual(await second.take(type('host.session.resumed')), { type: 'host.session.resumed', sessionId: id });
  assert.equal((await second.take(type('stream.keyframe'))).sessionId, id);
  assert.deepEqual(await client.take(type('session.resumed')), { type: 'session.resumed', sessionId: id });
  second.send(frame(true, 31));
  assert.equal((await client.take(Buffer.isBuffer))[12], 31, 'the picture goes on from the new channel');
  await client.none(type('session.ended'), 100);
  // The admin console names the record in both languages.
  assert.ok(Object.hasOwn(clientCodes, 'host_redial'));
});

test('The wait is kept: dials that come before it is over are refused, and the channel is asked once', async t => {
  const f = await fixture(t, { hostRedialMs: 3600000 });
  const first = await f.host(named, unheard);
  for (let n = 0; n < 3; n++) { assert.deepEqual(await f.dial(), { status: 409 }); await delay(60); }
  await until(() => first.pings >= 1, 'the held channel is asked');
  await delay(100);
  assert.equal(first.pings, 1, 'one question while it is unanswered');
  assert.equal(first.readyState, WebSocket.OPEN);
  assert.deepEqual(f.closes(), []);
});

test('A channel that answers stays: every dial is refused, its session is not touched', async t => {
  const f = await fixture(t, { hostRedialMs: 150 });
  const first = await f.host(), { client } = await f.streaming(first);
  for (let n = 1; n <= 3; n++) {
    const asked = Date.now();
    assert.deepEqual(await f.dial(), { status: 409 }, 'dial ' + n);
    // The answer (a pong; this Host says nothing else) has reached the broker.
    await until(async () => await f.lastSeen() >= asked, 'the answer of dial ' + n);
    assert.equal(first.pings, n, 'each dial asks again once the last question was answered');
    await delay(250);
  }
  assert.equal(first.readyState, WebSocket.OPEN, 'a live channel is never replaced');
  assert.deepEqual(f.closes(), []);
  await client.none(value => type('session.resuming')(value) || type('session.ended')(value), 50);
  first.send(frame(false, 7));
  assert.equal((await client.take(Buffer.isBuffer))[12], 7);
});

test('A channel that says anything stays as well, and gives way only once it is silent', async t => {
  const f = await fixture(t, { hostRedialMs: 150 });
  const first = await f.host(named, unheard);
  assert.deepEqual(await f.dial(), { status: 409 });
  await until(() => first.pings === 1, 'the held channel is asked');
  // No pong and no heartbeat, but a message (its capabilities again): the broker's answer shows it was read.
  first.json({ type: 'host.capabilities', capabilities });
  await first.take(type('host.capabilities.ack'));
  await delay(250);
  assert.deepEqual(await f.dial(), { status: 409 }, 'heard since the question: the wait starts again');
  await until(() => first.pings === 2, 'the held channel is asked again');
  assert.equal(first.readyState, WebSocket.OPEN);
  await delay(250);
  const second = await f.host();
  await closedSoon(first);
  assert.equal(second.readyState, WebSocket.OPEN);
});

test('A dial that names no machine is refused until the heartbeat, as before', async t => {
  const f = await fixture(t, { hostRedialMs: 100 });
  const first = await f.host(named, unheard);
  for (let n = 0; n < 3; n++) { assert.deepEqual(await f.dial({}), { status: 409 }); await delay(150); }
  assert.equal(first.pings, 0, 'a released Host is not asked: it may send large frames');
  assert.equal(first.readyState, WebSocket.OPEN);
  assert.deepEqual(f.closes(), []);
  // The same channel does give way to the machine it was approved on.
  assert.deepEqual(await f.dial(), { status: 409 });
  await delay(200);
  const second = await f.host();
  await closedSoon(first);
  assert.equal(second.readyState, WebSocket.OPEN);
});
