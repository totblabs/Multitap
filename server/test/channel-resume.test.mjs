// channel-resume-v1 (channel-resume.mjs): the side channels of a stream that
// resumed (session-resume-v1 / host-resume-v1) pair again in the same session,
// with the same checks as a first pair, and every other mix of peers keeps the
// released lifecycle (a closed pair is final, a dial while away is 401).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { devicePolicyKeys } from '../src/device-policy.mjs';
import { clipboardPolicyKeys } from '../src/clipboard-policy.mjs';
import { ChannelResume, channelResumeProtocol } from '../src/channel-resume.mjs';
import { captureAssignmentInput } from './fixtures/admin-assignment-input.mjs';

const origin = 'https://channel-resume-fixture.example';
const password = 'Channel-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789abc';
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
const releasedHost = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1', clipboard: true, printProtocol: 'print-v1', driveProtocol: 'drive-v1', usbProtocol: 'usb-v1' };
const newHost = { ...releasedHost, hostChannelResumeProtocol: channelResumeProtocol };
const kinds = ['clipboard', 'print', 'drive', 'usb'];
const deny = Object.fromEntries(devicePolicyKeys.map(key => [key, false]));
const devices = { ...deny, drives: true, printers: true, usbDevices: true };
const clipboardAll = Object.fromEntries(clipboardPolicyKeys.map(key => [key, true]));
const channelHeader = { 'X-Multitap-Channel-Resume': channelResumeProtocol };

async function fixture(t, relayOptions = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash });
  store.syncProxmox([{ vmid: 170, node: 'pve', name: 'VM 170', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-170');
  store.updateAssignmentPolicy('alice', 'pve-170', { devicePolicy: devices, clipboardPolicy: clipboardAll }, 'fixture');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  const proxmox = { machineIdentity: async () => ({ machineUuid }) };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 200, ...relayOptions }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`;
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  async function call(path, { method = 'GET', data, token, cookie, csrf, context } = {}) {
    data = captureAssignmentInput(store, path, data);
    const response = await fetch(base + '/api/v1' + path, { method,
      headers: { ...(context ? { 'X-Multitap-Takeover-Context': context } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}) },
      body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json(), headers: response.headers };
  }
  const adminLogin = await call('/admin/login', { method: 'POST', data: { username: 'admin', password } });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: adminLogin.body.csrfToken };
  const alice = (await call('/auth/login', { method: 'POST', data: { username: 'alice', password } })).body.sessionToken;
  const code = (await call('/admin/desktops/pve-170/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '0.2.0' } });
  assert.equal(enrolled.status, 201);
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  // The administrator changes alice's permissions for this desktop.
  const grant = async policy => assert.equal((await call('/admin/assignments/batch', { ...admin, method: 'PUT', data: { username: 'alice', assignments: [{ desktopId: 'pve-170', ...policy }] } })).status, 200);
  return { store, server, call, alice, admin, grant, hostToken: enrolled.body.hostToken, wsUrl };
}
function socket(url, authorization, headers = {}) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false });
    ws.once('error', reject);
    ws.once('unexpected-response', (_req, response) => { response.resume(); reject(Object.assign(new Error('upgrade_rejected'), { status: response.statusCode })); });
    ws.once('open', () => {
      const queue = [], waiters = [];
      ws.on('message', (data, binary) => {
        const value = binary ? data : JSON.parse(data.toString('utf8'));
        const index = waiters.findIndex(waiter => waiter.predicate(value));
        if (index >= 0) { const waiter = waiters.splice(index, 1)[0]; clearTimeout(waiter.timer); waiter.resolve(value); }
        else queue.push(value);
      });
      ws.take = (predicate = () => true, ms = 2000) => {
        const index = queue.findIndex(predicate);
        if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]);
        return new Promise((resolve, reject) => { const waiter = { predicate, resolve, timer: setTimeout(() => reject(new Error('message_timeout')), ms) }; waiters.push(waiter); });
      };
      ws.none = async (predicate, ms = 200) => { await delay(ms); assert.equal(queue.some(predicate), false, 'An unexpected message arrived'); };
      ws.json = value => ws.send(JSON.stringify(value));
      ws.ended = new Promise(done => ws.once('close', (code, reason) => done({ code, reason: reason.toString() })));
      resolve(ws);
    });
  });
}
const type = name => value => !Buffer.isBuffer(value) && value.type === name;
const frame = (key, marker) => { const bytes = Buffer.alloc(64); bytes[0] = 1; bytes[1] = key ? 1 : 0; bytes[12] = marker; return bytes; };
const status = async promise => { try { const ws = await promise; ws.terminate(); return 101; } catch (error) { return error.status; } };
async function host(f, capabilities = newHost) {
  const ws = await socket(f.wsUrl('/api/v1/hosts/channel'), 'Host ' + f.hostToken);
  ws.json({ type: 'host.capabilities', capabilities });
  assert.equal((await ws.take(type('host.capabilities.ack'))).accepted, true);
  return ws;
}
// A streaming session with every side channel granted that already showed its first picture.
async function streaming(f, hostWs, { header = channelHeader, resume = true } = {}) {
  const connection = await f.call('/desktops/pve-170/connect', { method: 'POST', token: f.alice, data: { mode: 'stream', printProtocol: 'print-v1', driveProtocol: 'drive-v1', usbProtocol: 'usb-v1', ...(resume ? { sessionResumeProtocol: 'session-resume-v1' } : {}) } });
  assert.equal(connection.status, 200, JSON.stringify(connection.body));
  const url = f.wsUrl('/api/v1/sessions/' + connection.body.sessionId);
  const client = await socket(url, 'Bearer ' + f.alice, header);
  const token = resume ? await client.take(type('session.resume.token')) : null;
  const start = await hostWs.take(type('session.start'));
  hostWs.json(streamInfo);
  await client.take(type('stream.info'));
  hostWs.send(frame(true, 1));
  await client.take(Buffer.isBuffer);
  return { id: start.sessionId, url, client, token, start, response: connection.body };
}
const dialClient = (f, s, kind) => socket(f.wsUrl(`/api/v1/sessions/${s.id}/${kind}`), 'Bearer ' + f.alice);
const dialHost = (f, s, kind) => socket(f.wsUrl(`/api/v1/hosts/sessions/${s.id}/${kind}`), 'Host ' + f.hostToken);
// Both peers dial and the relay pairs them.
async function pair(f, s, kind) {
  const client = await dialClient(f, s, kind), hostSide = await dialHost(f, s, kind);
  assert.equal((await client.take(type(kind + '.ready'))).sessionId, s.id);
  assert.equal((await hostSide.take(type(kind + '.ready'))).sessionId, s.id);
  return { client, host: hostSide };
}
async function pairs(f, s) { const all = {}; for (const kind of kinds) all[kind] = await pair(f, s, kind); return all; }
// Every socket of every pair hears why it ended, then closes.
async function ended(all, suffix) {
  for (const kind of kinds) for (const role of ['client', 'host']) {
    assert.equal((await all[kind][role].take(type(kind + '.error'))).reason, kind + suffix, `${kind} ${role}`);
    await all[kind][role].ended;
  }
}
async function resumeClient(f, s, token) {
  const client = await socket(s.url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': token, ...channelHeader });
  return { client, resumed: await client.take(type('session.resumed')) };
}

// Five interruptions per session stay inside the channel admission budget.
// Each new batch starts with a fresh session and the normal production limits.
if (process.env.MULTITAP_RESUME_STRESS === '1') {
  for (const side of ['client', 'host']) {
    for (let batch = 1; batch <= 4; batch++) {
      test('Repeated side channel recovery: ' + side + ' ' + batch, async t => {
        const f = await fixture(t);
        let control = await host(f);
        const s = await streaming(f, control);
        const session = f.server.relay.sessions.get(s.id);
        assert.ok(session);
        let all = await pairs(f, s);
        let token = s.token.token, client = s.client;
        const reconnectMs = [];
        for (let i = 0; i < 5; i++) {
          (side === 'client' ? client : control).terminate();
          await ended(all, '_stream_away');
          if (side === 'client') assert.equal((await control.take(type('session.channels'))).state, 'away');
          else await client.take(type('session.resuming'));
          await delay(3000);
          const start = performance.now();
          if (side === 'client') {
            const back = await resumeClient(f, s, token);
            client = back.client;
            assert.ok(back.resumed.token && back.resumed.token !== token);
            token = back.resumed.token;
            assert.equal((await control.take(type('session.channels'))).state, 'back');
          } else {
            control = await host(f);
            control.json({ type: 'host.session.resume', sessions: [s.id] });
            assert.deepEqual(await control.take(), { type: 'session.channels', sessionId: s.id, state: 'back' });
            assert.deepEqual(await control.take(), { type: 'host.session.resumed', sessionId: s.id });
            await client.take(type('session.resumed'));
          }
          await control.take(type('stream.keyframe'));
          const next = frame(true, 10 + i);
          control.send(next);
          assert.deepEqual(await client.take(Buffer.isBuffer), next);
          all = await pairs(f, s);
          assert.ok(f.server.relay.sessions.get(s.id) === session);
          reconnectMs.push(Number((performance.now() - start).toFixed(3)));
        }
        t.diagnostic(JSON.stringify({ side, batch, reconnectMs }));
        client.close(1000);
      });
    }
  }
}

test('channel-resume-v1 is granted only where the client asked, the Host redials and the session resumes', async t => {
  const f = await fixture(t);
  let hostWs = await host(f);
  let s = await streaming(f, hostWs);
  assert.equal(s.token.channelResumeProtocol, channelResumeProtocol);
  assert.equal(s.start.channelResumeProtocol, channelResumeProtocol);
  s.client.close(1000); await hostWs.take(type('session.stop'));
  // A released client: no header, so nothing changes for it or for the Host.
  s = await streaming(f, hostWs, { header: {} });
  assert.equal(s.token.channelResumeProtocol, undefined);
  assert.equal(s.start.channelResumeProtocol, undefined);
  s.client.close(1000); await hostWs.take(type('session.stop'));
  // A wrong marker is not the protocol.
  s = await streaming(f, hostWs, { header: { 'X-Multitap-Channel-Resume': 'channel-resume-v2' } });
  assert.equal(s.token.channelResumeProtocol, undefined); assert.equal(s.start.channelResumeProtocol, undefined);
  s.client.close(1000); await hostWs.take(type('session.stop'));
  // A session that does not resume has nothing to come back after.
  s = await streaming(f, hostWs, { resume: false });
  assert.equal(s.start.channelResumeProtocol, undefined);
  await s.client.none(value => !Buffer.isBuffer(value) && value.channelResumeProtocol !== undefined, 100);
  s.client.close(1000); await hostWs.take(type('session.stop'));
  hostWs.close(1000); await delay(50);
  // A released Host: the marker is not in its capabilities.
  hostWs = await host(f, releasedHost);
  s = await streaming(f, hostWs);
  assert.equal(s.token.channelResumeProtocol, undefined); assert.equal(s.start.channelResumeProtocol, undefined);
  for (const value of [{ ...releasedHost, hostChannelResumeProtocol: 'channel-resume-v2' }, { ...releasedHost, hostChannelResumeProtocol: true }]) {
    const relay = new ChannelResume({});
    assert.equal(relay.negotiate({ mode: 'stream', resume: true, host: { capabilities: value } }, channelResumeProtocol), false);
  }
});

test('a session that did not negotiate keeps the released lifecycle: a closed pair is final and a dial while away is refused', async t => {
  const f = await fixture(t);
  const hostWs = await host(f, releasedHost);
  const s = await streaming(f, hostWs);
  const all = await pairs(f, s);
  s.client.terminate();
  // The released reason, and nothing told to the Host.
  for (const kind of kinds) assert.equal((await all[kind].host.take(type(kind + '.error'))).reason, kind + '_unavailable', kind);
  // clipboard-redial-v1: the clipboard's own peers hear "not now" (503) while a side's socket is not open; the other three keep 401.
  for (const kind of kinds) assert.equal(await status(dialHost(f, s, kind)), kind === 'clipboard' ? 503 : 401, kind);
  await hostWs.none(type('session.channels'), 100);
  const { client } = await resumeClient(f, s, s.token.token);
  await hostWs.none(type('session.channels'), 100);
  // Printing, folders and USB stay closed for the session; the clipboard pairs again, as before.
  for (const kind of ['print', 'drive', 'usb']) assert.equal(await status(dialClient(f, s, kind)), 409, kind);
  await pair(f, s, 'clipboard');
  client.close(1000);
});

test('after the client was away every side channel pairs again in the same session', async t => {
  const f = await fixture(t);
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  const all = await pairs(f, s);
  s.client.terminate();
  // The pairs end at once with the reason both peers wait on, and the Host hears the client left.
  await ended(all, '_stream_away');
  assert.deepEqual(await hostWs.take(type('session.channels')), { type: 'session.channels', sessionId: s.id, state: 'away' });
  // A dial now is "not now", never the refusal that used to end the channel for good.
  for (const kind of kinds) assert.equal(await status(dialHost(f, s, kind)), 503, kind);
  for (const kind of kinds) assert.equal(await status(dialClient(f, s, kind)), 503, kind);
  const { client, resumed } = await resumeClient(f, s, s.token.token);
  assert.equal(resumed.channelResumeProtocol, channelResumeProtocol);
  assert.deepEqual(await hostWs.take(type('session.channels')), { type: 'session.channels', sessionId: s.id, state: 'back' });
  const again = await pairs(f, s);
  // The new pairs are ordinary pairs: a second resume brings them back too.
  client.terminate();
  await ended(again, '_stream_away');
  assert.equal((await hostWs.take(type('session.channels'))).state, 'away');
  const second = await resumeClient(f, s, resumed.token);
  assert.equal((await hostWs.take(type('session.channels'))).state, 'back');
  await pairs(f, s);
  second.client.close(1000);
});

test('after the Host was away every side channel pairs again, and the Host is told first whether the client is there', async t => {
  const f = await fixture(t);
  let hostWs = await host(f);
  const s = await streaming(f, hostWs);
  const all = await pairs(f, s);
  hostWs.terminate();
  await s.client.take(type('session.resuming'));
  // Not "authorization_revoked", and the held session is not stopped by a pair that outlived the Host's channel.
  await ended(all, '_stream_away');
  for (const kind of kinds) assert.equal(await status(dialClient(f, s, kind)), 503, kind);
  hostWs = await host(f);
  hostWs.json({ type: 'host.session.resume', sessions: [s.id] });
  assert.deepEqual(await hostWs.take(), { type: 'session.channels', sessionId: s.id, state: 'back' });
  assert.deepEqual(await hostWs.take(), { type: 'host.session.resumed', sessionId: s.id });
  await s.client.take(type('session.resumed'));
  await pairs(f, s);
  // The Host returns while the client is away: its channels wait for the client.
  s.client.terminate();
  assert.equal((await hostWs.take(type('session.channels'))).state, 'away');
  hostWs.terminate(); await delay(80);
  hostWs = await host(f);
  hostWs.json({ type: 'host.session.resume', sessions: [s.id] });
  assert.equal((await hostWs.take(type('session.channels'))).state, 'away');
  await hostWs.take(type('host.session.resumed'));
  for (const kind of kinds) assert.equal(await status(dialHost(f, s, kind)), 503, kind);
  const { client } = await resumeClient(f, s, s.token.token);
  assert.equal((await hostWs.take(type('session.channels'))).state, 'back');
  await pairs(f, s);
  client.close(1000);
});

test('an outage longer than the hold ends the session and no channel can be dialled', async t => {
  const f = await fixture(t, { resumeGraceMs: 150 });
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  const all = await pairs(f, s);
  s.client.terminate();
  await ended(all, '_stream_away');
  await hostWs.take(type('session.stop'), 3000);
  for (const kind of kinds) { assert.equal(await status(dialHost(f, s, kind)), 401, kind); assert.equal(await status(dialClient(f, s, kind)), 401, kind); }
  assert.equal(await status(socket(s.url, 'Bearer ' + f.alice, { 'X-Multitap-Resume': s.token.token, ...channelHeader })), 401);
});

test('a permission the administrator turned off during the outage stays off for the session', async t => {
  const f = await fixture(t);
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  const all = await pairs(f, s);
  s.client.terminate();
  await ended(all, '_stream_away');
  // Printers and the clipboard's files are taken away; folders and USB stay.
  await f.grant({ devicePolicy: { ...devices, printers: false }, clipboardPolicy: { ...clipboardAll, filesToRemote: false } });
  // Turned on again before the client is back: still off for this session, as for a pair that was open.
  await f.grant({ devicePolicy: devices, clipboardPolicy: clipboardAll });
  const { client } = await resumeClient(f, s, s.token.token);
  // "Never in this session": 409 for printing, 403 for the clipboard (clipboard-redial-v1: its peers dial a 409 again).
  for (const [kind, never] of [['print', 409], ['clipboard', 403]]) { assert.equal(await status(dialClient(f, s, kind)), never, kind); assert.equal(await status(dialHost(f, s, kind)), never, kind); }
  const drive = await pair(f, s, 'drive'), usb = await pair(f, s, 'usb');
  // Turned off while the pair is open: that end is final too.
  await f.grant({ devicePolicy: { ...devices, drives: false } });
  assert.equal((await drive.client.take(type('drive.error'))).reason, 'drive_policy_changed');
  await f.grant({ devicePolicy: devices });
  assert.equal(await status(dialClient(f, s, 'drive')), 409);
  // A permission that is simply off at the dial is the released refusal.
  await f.grant({ devicePolicy: { ...devices, usbDevices: false } });
  assert.equal((await usb.host.take(type('usb.error'))).reason, 'usb_policy_changed');
  assert.equal(await status(dialHost(f, s, 'usb')), 409);
  client.close(1000);
});

test('a pair that ended for a reason of its own stays closed, a transport end may be dialled again', async t => {
  const f = await fixture(t);
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  // A violation is final, as before.
  let print = await pair(f, s, 'print');
  print.client.json({ type: 'print.nonsense' });
  assert.equal((await print.host.take(type('print.error'))).reason, 'print_invalid_message');
  assert.equal(await status(dialClient(f, s, 'print')), 409);
  // A lost socket is not: both peers dial a fresh pair.
  let usb = await pair(f, s, 'usb');
  usb.client.terminate();
  assert.equal((await usb.host.take(type('usb.error'))).reason, 'usb_transport_closed');
  usb = await pair(f, s, 'usb');
  // The same peer dials again while the broker still holds its old socket (a network change the broker has
  // not noticed): the old pair is gone, the other peer hears a transport end and dials too.
  const drive = await pair(f, s, 'drive');
  const fresh = await dialClient(f, s, 'drive');
  assert.equal((await drive.host.take(type('drive.error'))).reason, 'drive_transport_closed');
  await drive.client.ended;
  const hostSide = await dialHost(f, s, 'drive');
  await fresh.take(type('drive.ready')); await hostSide.take(type('drive.ready'));
  s.client.close(1000);
  await hostWs.take(type('session.stop'));
  // The session ended: nothing can be dialled.
  for (const kind of kinds) assert.equal(await status(dialClient(f, s, kind)), 401, kind);
});

test('a channel that meets a line already closing has lost a line, not its place: every pair may be dialled again', async t => {
  const f = await fixture(t);
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  const { relay } = f.server, session = relay.sessions.get(s.id);
  // The broker's side of a socket whose end has begun and whose close has not been handled yet.
  const closing = ws => Object.defineProperty(ws, 'readyState', { get: () => WebSocket.CLOSING, configurable: true });
  // A message for a peer whose own socket of the pair is closing.
  for (const kind of kinds) {
    const one = await pair(f, s, kind), held = session[kind + 'Pair'];
    closing(held.client);
    relay[kind].send(held, 'client', { type: kind + '.fixture' });
    assert.equal((await one.host.take(type(kind + '.error'))).reason, kind + '_transport_closed', kind);
    await one.client.ended; await one.host.ended;
  }
  // The stream's own line to the client, then to the Host, is closing: a dial and the sweep meet it.
  for (const side of ['client', 'host']) {
    const all = await pairs(f, s), line = side === 'client' ? session.ws : session.host.ws;
    closing(line);
    for (const kind of kinds) assert.equal(relay.channels.refusal(session, kind), 503, side + ' ' + kind);
    relay.clipboard.revalidate(); relay.print.revalidate(); relay.drive.revalidate(); relay.usb.revalidate();
    delete line.readyState;
    assert.ok(relay.sessions.get(s.id) === session, 'The session goes on: ' + side);
    await ended(all, '_stream_away');
  }
  await pairs(f, s);
  s.client.close(1000);
  await hostWs.take(type('session.stop'));
});

test('new pairs are bounded per channel and session', async t => {
  const f = await fixture(t);
  f.server.relay.channels.maxPairs = 2;
  const hostWs = await host(f);
  const s = await streaming(f, hostWs);
  for (let n = 0; n < 2; n++) { const usb = await pair(f, s, 'usb'); usb.client.terminate(); await usb.host.take(type('usb.error')); await usb.host.ended; }
  assert.equal(await status(dialClient(f, s, 'usb')), 503);
  // Another channel has its own count.
  await pair(f, s, 'print');
  // The window passes.
  f.server.relay.channels.windowMs = 1; await delay(20);
  await pair(f, s, 'usb');
  s.client.close(1000);
});

test('a line that keeps breaking does not use up the pairs: the count starts over with every outage', async t => {
  const f = await fixture(t);
  f.server.relay.channels.maxPairs = 2;
  let control = await host(f);
  const s = await streaming(f, control);
  let all = await pairs(f, s), token = s.token.token, client = s.client;
  for (let n = 0; n < 6; n++) {
    if (n % 2) {
      control.terminate(); await ended(all, '_stream_away'); await client.take(type('session.resuming'));
      control = await host(f); control.json({ type: 'host.session.resume', sessions: [s.id] });
      assert.equal((await control.take(type('session.channels'))).state, 'back');
      await control.take(type('host.session.resumed')); await client.take(type('session.resumed'));
    } else {
      client.terminate(); await ended(all, '_stream_away'); assert.equal((await control.take(type('session.channels'))).state, 'away');
      const back = await resumeClient(f, s, token); client = back.client; token = back.resumed.token;
      assert.equal((await control.take(type('session.channels'))).state, 'back');
    }
    all = await pairs(f, s);
  }
  // Without an outage the bound stands.
  all.usb.client.terminate(); await all.usb.host.take(type('usb.error')); await all.usb.host.ended;
  const usb = await pair(f, s, 'usb'); usb.client.terminate(); await usb.host.take(type('usb.error')); await usb.host.ended;
  assert.equal(await status(dialClient(f, s, 'usb')), 503);
  client.close(1000);
});

test('a client that returns before the broker saw it go does not use up the pairs either', async t => {
  const f = await fixture(t);
  f.server.relay.channels.maxPairs = 2;
  const control = await host(f);
  const s = await streaming(f, control);
  let token = s.token.token, client = s.client;
  await pairs(f, s);
  for (let n = 0; n < 5; n++) {
    const back = await resumeClient(f, s, token); client = back.client; token = back.resumed.token;
    await pairs(f, s);
  }
  // Without a return the bound stands.
  await pair(f, s, 'usb');
  assert.equal(await status(dialClient(f, s, 'usb')), 503);
  client.close(1000);
});

// R7. The old desktop is still online and fully capable in both cases.
// Only the current account's assignment may grant a side channel.
const noClipboard = Object.fromEntries(clipboardPolicyKeys.map(key => [key, false]));
const target = '/desktops/pve-170';

async function retired(f, control, old, channels, reason) {
  const message = await old.client.take(type('session.ended'));
  assert.equal(message.reason, reason);
  if (reason === 'taken_over') {
    assert.equal(message.detail, 'other_account');
    assert.equal(message.by, 'bobby');
  }
  assert.ok((await control.take(type('input.reset'))).sessionId === old.id);
  const stop = await control.take(type('session.stop'));
  assert.ok(stop.sessionId === old.id);
  assert.equal(stop.reason, reason);
  await old.client.ended;
  for (const kind of kinds) {
    for (const role of ['client', 'host']) {
      const ws = channels[kind][role];
      assert.equal((await ws.take(type(kind + '.error'))).reason, 'session_ended', kind + ' ' + role);
      await ws.ended;
    }
    assert.equal(await status(dialClient(f, old, kind)), 401, kind + ' retired client');
    assert.equal(await status(dialHost(f, old, kind)), 401, kind + ' retired Host');
  }
  assert.equal(await status(socket(old.url, 'Bearer ' + f.alice,
    { 'X-Multitap-Resume': old.token.token, ...channelHeader })), 401);
  assert.equal(f.server.relay.sessions.has(old.id), false);
}

async function restricted(f, current, drives) {
  const { response, start } = current;
  assert.ok(response.sessionId === current.id);
  for (const payload of [response, start]) {
    assert.deepEqual(payload.clipboardPolicy, noClipboard);
    for (const key of ['usbProtocol', 'usbGrant', 'printProtocol']) assert.equal(key in payload, false, key);
    assert.equal(payload.driveProtocol, drives ? 'drive-v1' : undefined);
  }
  for (const kind of kinds) {
    const granted = drives && kind === 'drive';
    assert.equal(typeof response[kind + 'WebSocketUrl'], granted ? 'string' : 'undefined', kind + ' connect');
    assert.equal(typeof start[kind + 'Url'], granted ? 'string' : 'undefined', kind + ' start');
    if (granted) continue;
    const refused = kind === 'clipboard' ? 403 : 401;
    assert.equal(await status(dialClient(f, current, kind)), refused, kind + ' restricted client');
    assert.equal(await status(dialHost(f, current, kind)), refused, kind + ' restricted Host');
  }
}

test('An ordinary account takeover closes all old pairs and grants only the new account’s drive', { timeout: 15000 }, async t => {
  const f = await fixture(t), control = await host(f);
  const user = f.store.findUser('alice');
  assert.equal(user.role, 'user');
  f.store.addUser({ name: 'bobby', passwordHash: user.password_hash, role: 'user' });
  assert.equal((await f.call('/admin/assignments/batch', { ...f.admin, method: 'PUT',
    data: { username: 'bobby', assignments: [{ desktopId: 'pve-170', devicePolicy: { ...deny, drives: true }, clipboardPolicy: noClipboard }] } })).status, 200);
  const login = await f.call('/auth/login', { method: 'POST', data: { username: 'bobby', password } });
  assert.equal(login.status, 200);
  const token = login.body.sessionToken;
  const old = await streaming(f, control), channels = await pairs(f, old);
  const busy = await f.call(target + '/connect', { method: 'POST', token, context: 'v1' });
  assert.equal(busy.status, 409);
  assert.equal(busy.body.error.code, 'desktop_busy');
  const { takeover, takeoverOffer } = busy.body.error.details;
  assert.equal(takeover, true);
  assert.deepEqual(takeoverOffer.sessions.map(item => item.username), ['alice']);
  // A review by itself cannot end the current user's stream.
  control.send(frame(true, 2));
  assert.equal((await old.client.take(Buffer.isBuffer))[12], 2);

  const accept = () => f.call(target + '/takeover', { method: 'POST', token, context: 'v1', data: { context: takeoverOffer.context } });
  const confirmed = await accept();
  assert.equal(confirmed.status, 200);
  assert.equal(confirmed.body.released, true);
  await retired(f, control, old, channels, 'taken_over');
  // The existing helpers use f.alice as the client credential. Keep the first
  // account available for the cross-account check below.
  const incoming = { ...f, alice: token };
  const current = await streaming(incoming, control);
  assert.ok(current.id !== old.id);
  await restricted(incoming, current, true);
  assert.equal(await status(dialClient(f, current, 'drive')), 401);
  const drive = await pair(incoming, current, 'drive');
  const shared = { type: 'drive.shares', shares: [{ id: 'd00000001', name: 'Fixture', readOnly: false }] };
  drive.client.json(shared);
  assert.deepEqual(await drive.host.take(type('drive.shares')), shared);
  const replay = await accept();
  assert.equal(replay.status, 409);
  assert.equal(replay.body.error.code, 'takeover_context_stale');
  assert.equal(f.store.db.prepare("SELECT COUNT(*) n FROM audit_events WHERE event='session_taken_over'").get().n, 1);
  control.send(frame(true, 3));
  assert.equal((await current.client.take(Buffer.isBuffer))[12], 3);
  current.client.json({ type: 'session.stop' });
  assert.equal((await control.take(type('session.stop'))).reason, 'client_stopped');
});

test('Revoking the entire assignment closes every pair and reassigning starts without device grants', { timeout: 15000 }, async t => {
  const f = await fixture(t), control = await host(f);
  const old = await streaming(f, control), channels = await pairs(f, old);
  const data = { username: 'alice', desktopId: 'pve-170' };
  assert.equal((await f.call('/admin/assignments', { ...f.admin, method: 'DELETE', data })).status, 200);
  await retired(f, control, old, channels, 'authorization_revoked');
  assert.equal((await f.call('/auth/me', { token: f.alice })).status, 200);
  assert.deepEqual((await f.call('/desktops', { token: f.alice })).body.desktops, []);
  assert.equal((await f.call(target + '/connect', { method: 'POST', token: f.alice })).status, 404);
  assert.equal((await f.call('/admin/assignments', { ...f.admin, method: 'POST', data })).status, 200);
  const account = f.store.findUser('alice');
  assert.deepEqual(f.store.devicePolicy(account.id, data.desktopId), deny);
  assert.deepEqual(f.store.clipboardPolicy(account.id, data.desktopId), noClipboard);
  const current = await streaming(f, control);
  assert.ok(current.id !== old.id);
  await restricted(f, current, false);
  control.send(frame(true, 4));
  assert.equal((await current.client.take(Buffer.isBuffer))[12], 4);
  current.client.json({ type: 'session.stop' });
  assert.equal((await control.take(type('session.stop'))).reason, 'client_stopped');
});
