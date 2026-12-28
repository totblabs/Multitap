import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { pointerHoldProtocol, pointerHoldCapability, requestedPointerHold, negotiatePointerHold, validPointerHold, pointerHeld } from '../src/pointer-hold.mjs';

// The held pointer (pointer-hold-v1): the client says that it holds the mouse, the Host how the desktop's pointer
// stands. Exact negotiation (with cursor-v1 and relative-mouse-v1, one output), both messages, released peers
// unchanged. Real broker and WebSockets, fake Host/client.
const origin = 'https://pointer-fixture.example';
const password = 'Pointer-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789ac7';
const releasedHost = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true };
const holdHost = { ...releasedHost, cursorProtocol: 'cursor-v1', relativeMouseProtocol: 'relative-mouse-v1', pointerHoldProtocol: 'pointer-hold-v1' };
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1920, height: 1080, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: true } };
const cursorAndMouse = { cursorProtocol: 'cursor-v1', relativeMouseProtocol: 'relative-mouse-v1' };
const asked = { ...cursorAndMouse, pointerHoldProtocol: 'pointer-hold-v1' };
const held = { type: 'pointer.held', device: true, movement: false, x: 0.5, y: 0.25, left: 0, top: 0, right: 1, bottom: 1 };

async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash, role: 'user' });
  store.syncProxmox([{ vmid: 175, node: 'pve', name: 'VM 175', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-175');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), 'fixture');
  const proxmox = { machineIdentity: async () => ({ machineUuid }) };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 200 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`;
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  async function call(path, { method = 'GET', data, token, cookie, csrf } = {}) {
    const response = await fetch(base + '/api/v1' + path, { method,
      headers: { ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(method !== 'GET' ? { 'Content-Type': 'application/json', Origin: origin, ...(csrf ? { 'X-CSRF-Token': csrf } : {}) } : {}) },
      body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, body: await response.json() };
  }
  const adminLogin = await fetch(base + '/api/v1/admin/login', { method: 'POST', headers: { 'Content-Type': 'application/json', Origin: origin }, body: JSON.stringify({ username: 'admin', password }) });
  const admin = { cookie: adminLogin.headers.get('set-cookie').split(';')[0], csrf: (await adminLogin.json()).csrfToken };
  const alice = (await call('/auth/login', { method: 'POST', data: { username: 'alice', password } })).body.sessionToken;
  const code = (await call('/admin/desktops/pve-175/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  async function host(capabilities) {
    const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '1.1.10' } });
    assert.equal(enrolled.status, 201);
    const ws = await socket(wsUrl('/api/v1/hosts/channel'), 'Host ' + enrolled.body.hostToken);
    ws.json({ type: 'host.capabilities', capabilities });
    assert.equal((await ws.take(value => value.type === 'host.capabilities.ack')).accepted, true);
    return ws;
  }
  const connect = extra => call('/desktops/pve-175/connect', { method: 'POST', token: alice, data: { mode: 'stream', ...extra } });
  const client = sessionId => socket(wsUrl('/api/v1/sessions/' + sessionId), 'Bearer ' + alice);
  async function stream(hostSocket, extra = {}) {
    const response = await connect(extra);
    assert.equal(response.status, 200, JSON.stringify(response.body));
    const controller = await client(response.body.sessionId);
    const start = await hostSocket.take(value => value.type === 'session.start');
    hostSocket.json(streamInfo); await controller.take(value => value.type === 'stream.info');
    return { response, controller, start, sessionId: response.body.sessionId };
  }
  return { call, alice, host, connect, stream, wsUrl };
}
async function socket(url, authorization, headers = {}) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false });
    ws.once('error', reject);
    ws.once('open', () => {
      const queue = [], waiters = [];
      ws.on('message', (data, binary) => {
        const value = binary ? data : JSON.parse(data.toString('utf8'));
        const index = waiters.findIndex(waiter => waiter.predicate(value));
        if (index >= 0) { const waiter = waiters.splice(index, 1)[0]; clearTimeout(waiter.timer); waiter.resolve(value); } else queue.push(value);
      });
      ws.take = (predicate = () => true) => {
        const index = queue.findIndex(predicate);
        if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]);
        return new Promise((done, fail) => { const waiter = { predicate, resolve: done, timer: setTimeout(() => fail(new Error('message_timeout')), 2000) }; waiters.push(waiter); });
      };
      ws.json = value => ws.send(JSON.stringify(value));
      resolve(ws);
    });
  });
}
const closed = ws => new Promise(resolve => { if (ws.readyState === WebSocket.CLOSED) resolve(); else ws.once('close', resolve); });
const code = fn => { try { fn(); return 'accepted'; } catch (error) { return error.code; } };

test('Capability, request, negotiation and message rules are exact', () => {
  assert.equal(pointerHoldProtocol, 'pointer-hold-v1');
  assert.equal(pointerHoldCapability(holdHost), true);
  for (const value of [releasedHost, { ...holdHost, pointerHoldProtocol: 'pointer-hold-v2' }, { ...holdHost, cursorProtocol: undefined }, { ...holdHost, relativeMouseProtocol: undefined }, undefined, null])
    assert.equal(pointerHoldCapability(value), false, JSON.stringify(value));
  assert.equal(requestedPointerHold('stream', undefined), false);
  assert.equal(requestedPointerHold('stream', 'pointer-hold-v1'), true);
  for (const [mode, value] of [['rdp', 'pointer-hold-v1'], ['stream', 'pointer-hold-v2'], ['stream', ''], ['stream', null], ['stream', true]])
    assert.equal(code(() => requestedPointerHold(mode, value)), 'invalid_pointer_hold_protocol', `${mode} ${value}`);
  const all = { cursor: true, relativeMouse: true, tracks: null };
  assert.equal(negotiatePointerHold(true, { capabilities: holdHost }, all), true);
  assert.equal(negotiatePointerHold(false, { capabilities: holdHost }, all), false, 'never granted unrequested');
  assert.equal(negotiatePointerHold(true, { capabilities: releasedHost }, all), false, 'a released Host: not granted, not refused');
  for (const lacking of [{ cursor: false }, { relativeMouse: false }, { tracks: [{ id: '0' }] }]) assert.equal(negotiatePointerHold(true, { capabilities: holdHost }, { ...all, ...lacking }), false, JSON.stringify(lacking));
  assert.equal(validPointerHold({ type: 'pointer.hold', on: true }), true); assert.equal(validPointerHold({ type: 'pointer.hold', on: false }), true);
  for (const value of [{ type: 'pointer.hold' }, { type: 'pointer.hold', on: 1 }, { type: 'pointer.hold', on: true, x: 1 }, { type: 'pointer.held', on: true }, null, []]) assert.equal(validPointerHold(value), false, JSON.stringify(value));
  assert.deepEqual(pointerHeld({ ...held, sessionId: 's' }), { sessionId: 's', held });
  for (const value of [held, { ...held, sessionId: 1 }, { ...held, sessionId: 's', x: 1.01 }, { ...held, sessionId: 's', y: -0.1 }, { ...held, sessionId: 's', x: '0' }, { ...held, sessionId: 's', left: 1 }, { ...held, sessionId: 's', bottom: 0 },
    { ...held, sessionId: 's', device: 1 }, { ...held, sessionId: 's', movement: null }, { ...held, sessionId: 's', extra: 1 }, (({ right, ...rest }) => ({ ...rest, sessionId: 's' }))(held), null, []]) assert.equal(pointerHeld(value), null, JSON.stringify(value));
});

test('Granted: the inventory, start and response carry it, and both words arrive', async t => {
  const f = await fixture(t); const host = await f.host(holdHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.pointerHoldProtocol, 'pointer-hold-v1');
  const { response, controller, start, sessionId } = await f.stream(host, asked);
  assert.equal(response.body.pointerHoldProtocol, 'pointer-hold-v1');
  assert.equal(start.pointerHoldProtocol, 'pointer-hold-v1');
  controller.json({ type: 'pointer.hold', on: true });
  assert.deepEqual(await host.take(value => value.type === 'pointer.hold'), { type: 'pointer.hold', on: true, sessionId });
  host.json({ ...held, sessionId });
  assert.deepEqual(await controller.take(value => value.type === 'pointer.held'), held);
  // A word about another (retired) session is not relayed.
  host.json({ ...held, sessionId: '00000000-0000-4000-8000-000000000000', x: 0.9 });
  host.json({ ...held, sessionId, movement: true });
  assert.equal((await controller.take(value => value.type === 'pointer.held')).movement, true);
  // Places and movement go on as in any session with relative-mouse-v1.
  controller.json({ type: 'input', event: 'move', x: 1, y: 0 }); controller.json({ type: 'input', event: 'moveRelative', dx: 3, dy: -2 });
  assert.equal((await host.take(value => value.event === 'move')).x, 1); assert.equal((await host.take(value => value.event === 'moveRelative')).dx, 3);
  controller.json({ type: 'pointer.hold', on: false });
  assert.equal((await host.take(value => value.type === 'pointer.hold')).on, false);
  controller.json({ type: 'pointer.hold', on: 'yes' });
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(controller);
});

test('A malformed word of the Host ends its channel', async t => {
  const f = await fixture(t); const host = await f.host(holdHost);
  const { controller, sessionId } = await f.stream(host, asked);
  host.json({ ...held, sessionId, x: 2 });
  await controller.take(value => value.type === 'session.ended'); await closed(host);
});

test('A released Host, or a client that did not ask: no grant, no marker, the word ends the session', async t => {
  const f = await fixture(t); const old = await f.host(releasedHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.pointerHoldProtocol, undefined);
  const { response, controller, start } = await f.stream(old, asked);
  assert.equal(response.body.pointerHoldProtocol, undefined, 'not refused, only ungranted');
  assert.equal('pointerHoldProtocol' in start, false);
  controller.json({ type: 'pointer.hold', on: true });
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(controller);

  const g = await fixture(t); const capable = await g.host(holdHost);
  const plain = await g.stream(capable, cursorAndMouse);
  assert.equal(plain.response.body.pointerHoldProtocol, undefined, 'never granted unrequested');
  assert.equal('pointerHoldProtocol' in plain.start, false);
  plain.controller.json({ type: 'pointer.hold', on: true });
  assert.equal((await plain.controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(plain.controller);
});

test('A malformed connect field is refused before any session', async t => {
  const f = await fixture(t); await f.host(holdHost);
  for (const pointerHoldProtocol of ['pointer-hold-v2', 1, null, '']) {
    const response = await f.connect({ ...cursorAndMouse, pointerHoldProtocol });
    assert.equal(response.status, 400, String(pointerHoldProtocol)); assert.equal(response.body.error.code, 'invalid_pointer_hold_protocol');
  }
  const alone = await f.connect({ pointerHoldProtocol: 'pointer-hold-v1' });
  assert.equal(alone.status, 200); assert.equal(alone.body.pointerHoldProtocol, undefined, 'without the cursor and the movement there is no held pointer');
});
