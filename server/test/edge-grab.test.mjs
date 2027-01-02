import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { safeClientDiagnosticReport } from '../src/client-diagnostics.mjs';
import { edgeGrabProtocol, edgeGrabCapability, requestedEdgeGrab, negotiateEdgeGrab, validEdgeInput, edgeLine } from '../src/edge-grab.mjs';

// Edges by finger (edge-grab-v1): the client asks about a resting finger, the Host names a line near it, and the client
// says when the finger holds it. Exact negotiation (with touch-input-v1, one output), the three messages, released peers
// unchanged. Real broker and WebSockets, fake Host/client.
const origin = 'https://edge-fixture.example';
const password = 'Edge-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789ac8';
const releasedHost = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, touchInputProtocol: 'touch-input-v1' };
const edgeHost = { ...releasedHost, edgeGrabProtocol: 'edge-grab-v1' };
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1920, height: 1080, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: true } };
const asked = { touchInputProtocol: 'touch-input-v1', edgeGrabProtocol: 'edge-grab-v1' };
const question = { type: 'input', event: 'edge', id: 3, x: 0.5, y: 0.25, w: 0.01, h: 0.016 };
const line = { type: 'edge.line', id: 3, x: 0.505, y: 0.25, left: 0.505, top: 0.1, right: 0.505, bottom: 0.9 };

async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash, role: 'user' });
  store.syncProxmox([{ vmid: 176, node: 'pve', name: 'VM 176', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-176');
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
  const code = (await call('/admin/desktops/pve-176/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  async function host(capabilities) {
    const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '1.1.10' } });
    assert.equal(enrolled.status, 201);
    const ws = await socket(wsUrl('/api/v1/hosts/channel'), 'Host ' + enrolled.body.hostToken);
    ws.json({ type: 'host.capabilities', capabilities });
    assert.equal((await ws.take(value => value.type === 'host.capabilities.ack')).accepted, true);
    return ws;
  }
  const connect = extra => call('/desktops/pve-176/connect', { method: 'POST', token: alice, data: { mode: 'stream', ...extra } });
  async function stream(hostSocket, extra = {}) {
    const response = await connect(extra);
    assert.equal(response.status, 200, JSON.stringify(response.body));
    const controller = await socket(wsUrl('/api/v1/sessions/' + response.body.sessionId), 'Bearer ' + alice);
    const start = await hostSocket.take(value => value.type === 'session.start');
    hostSocket.json(streamInfo); await controller.take(value => value.type === 'stream.info');
    return { response, controller, start, sessionId: response.body.sessionId };
  }
  return { call, alice, host, connect, stream };
}
async function socket(url, authorization) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(url, { headers: { Authorization: authorization }, perMessageDeflate: false });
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
      ws.waiting = predicate => queue.some(predicate);
      ws.json = value => ws.send(JSON.stringify(value));
      resolve(ws);
    });
  });
}
const closed = ws => new Promise(resolve => { if (ws.readyState === WebSocket.CLOSED) resolve(); else ws.once('close', resolve); });
const code = fn => { try { fn(); return 'accepted'; } catch (error) { return error.code; } };
const without = (value, key) => { const { [key]: _, ...rest } = value; return rest; };

test('Capability, request, negotiation and message rules are exact', () => {
  assert.equal(edgeGrabProtocol, 'edge-grab-v1');
  assert.equal(edgeGrabCapability(edgeHost), true);
  for (const value of [releasedHost, { ...edgeHost, edgeGrabProtocol: 'edge-grab-v2' }, { ...edgeHost, touchInputProtocol: undefined }, undefined, null]) assert.equal(edgeGrabCapability(value), false, JSON.stringify(value));
  assert.equal(requestedEdgeGrab('stream', undefined), false);
  assert.equal(requestedEdgeGrab('stream', 'edge-grab-v1'), true);
  for (const [mode, value] of [['rdp', 'edge-grab-v1'], ['stream', 'edge-grab-v2'], ['stream', ''], ['stream', null], ['stream', true]]) assert.equal(code(() => requestedEdgeGrab(mode, value)), 'invalid_edge_grab_protocol', `${mode} ${value}`);
  const all = { touchInput: true, tracks: null };
  assert.equal(negotiateEdgeGrab(true, { capabilities: edgeHost }, all), true);
  assert.equal(negotiateEdgeGrab(false, { capabilities: edgeHost }, all), false, 'never granted unrequested');
  assert.equal(negotiateEdgeGrab(true, { capabilities: releasedHost }, all), false, 'a released Host: not granted, not refused');
  for (const lacking of [{ touchInput: false }, { tracks: [{ id: '0' }] }]) assert.equal(negotiateEdgeGrab(true, { capabilities: edgeHost }, { ...all, ...lacking }), false, JSON.stringify(lacking));

  const take = { type: 'input', event: 'edgeTake', id: 3 };
  for (const value of [question, { ...question, x: 0, y: 1, w: 1, h: 1 }, { ...question, id: 0 }, take, { ...take, id: 0x7fffffff }]) assert.equal(validEdgeInput(value), true, JSON.stringify(value));
  for (const value of [without(question, 'w'), { ...question, more: 1 }, { ...question, id: -1 }, { ...question, id: 1.5 }, { ...question, id: 0x80000000 }, { ...question, id: '3' }, { ...question, x: 1.01 }, { ...question, y: -0.01 }, { ...question, w: 0 }, { ...question, h: 0 },
    { ...question, h: 1.01 }, { ...question, x: '0.5' }, { ...question, type: 'inputs' }, { ...question, event: 'edges' }, without(take, 'id'), { ...take, x: 0.5 }, { ...take, id: null }, { ...take, type: 'edge' }, null, [], 'edge']) assert.equal(validEdgeInput(value), false, JSON.stringify(value));

  assert.deepEqual(edgeLine({ ...line, sessionId: 's' }), { sessionId: 's', line });
  const level = { ...line, x: 0.5, y: 0.6, left: 0.2, right: 0.8, top: 0.6, bottom: 0.6 }, corner = { ...line, x: 0.8, y: 0.9, left: 0.2, right: 0.8, top: 0.3, bottom: 0.9 };
  for (const value of [level, corner]) assert.deepEqual(edgeLine({ ...value, sessionId: 's' }), { sessionId: 's', line: value }, JSON.stringify(value));
  for (const value of [line, { ...line, sessionId: 1 }, { ...line, sessionId: 's', id: -1 }, { ...line, sessionId: 's', x: 0.504 }, { ...line, sessionId: 's', x: 0.506 }, { ...line, sessionId: 's', top: 0.3 }, { ...line, sessionId: 's', bottom: 0.2 }, { ...line, sessionId: 's', right: 1.1 },
    { ...line, sessionId: 's', top: 0.25, bottom: 0.25 }, { ...line, sessionId: 's', y: '0.25' }, { ...line, sessionId: 's', more: 1 }, { ...without(line, 'left'), sessionId: 's' }, { ...line, sessionId: 's', type: 'edge' }, null, []]) assert.equal(edgeLine(value), null, JSON.stringify(value));
});

test('Granted: the inventory, start and response carry it, and all three words arrive', async t => {
  const f = await fixture(t); const host = await f.host(edgeHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.edgeGrabProtocol, 'edge-grab-v1');
  const { response, controller, start, sessionId } = await f.stream(host, asked);
  assert.equal(response.body.edgeGrabProtocol, 'edge-grab-v1');
  assert.equal(start.edgeGrabProtocol, 'edge-grab-v1');
  const touch = phase => ({ type: 'input', event: 'touch', contacts: [{ id: 3, phase, x: 0.5, y: 0.25 }] });
  // In the order they were sent, between the touches.
  controller.json(touch('down')); controller.json(question); controller.json(touch('move')); controller.json({ type: 'input', event: 'edgeTake', id: 3 }); controller.json(touch('up'));
  const order = []; for (let n = 0; n < 5; n++) { const value = await host.take(value => value.type === 'input'); order.push(value.event === 'touch' ? value.contacts[0].phase : value.event); if (value.event === 'edge') { const { sessionId: named, ...rest } = value; assert.deepEqual(rest, question); } }
  assert.deepEqual(order, ['down', 'edge', 'move', 'edgeTake', 'up']);
  host.json({ ...line, sessionId });
  assert.deepEqual(await controller.take(value => value.type === 'edge.line'), line);
  // A word about another (retired) session is not relayed.
  host.json({ ...line, sessionId: '00000000-0000-4000-8000-000000000000', id: 9 });
  host.json({ ...line, sessionId, id: 4 });
  assert.equal((await controller.take(value => value.type === 'edge.line')).id, 4);
  controller.json({ ...question, w: 2 });
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(controller);
});

test('A malformed line of the Host ends its channel', async t => {
  const f = await fixture(t); const host = await f.host(edgeHost);
  const { controller, sessionId } = await f.stream(host, asked);
  host.json({ ...line, sessionId, x: 0.9 });
  await controller.take(value => value.type === 'session.ended'); await closed(host);
});

test('A released Host, or a client that did not ask: no grant, no marker, the question ends the session', async t => {
  const f = await fixture(t); const old = await f.host(releasedHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.edgeGrabProtocol, undefined);
  const { response, controller, start } = await f.stream(old, asked);
  assert.equal(response.body.edgeGrabProtocol, undefined, 'not refused, only ungranted'); assert.equal(response.body.touchInputProtocol, 'touch-input-v1');
  assert.equal(start.edgeGrabProtocol, undefined);
  controller.json(question);
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input'); await closed(controller);
});

test('A client that did not ask gets no line, and a Host that names one unasked loses its channel; touches alone are as they were', async t => {
  const f = await fixture(t); const host = await f.host(edgeHost);
  const { response, controller, start, sessionId } = await f.stream(host, { touchInputProtocol: 'touch-input-v1' });
  assert.equal(response.body.edgeGrabProtocol, undefined); assert.equal(start.edgeGrabProtocol, undefined);
  controller.json({ type: 'input', event: 'touch', contacts: [{ id: 1, phase: 'down', x: 0.1, y: 0.1 }] });
  assert.equal((await host.take(value => value.event === 'touch')).contacts[0].phase, 'down');
  host.json({ ...line, sessionId });
  await controller.take(value => value.type === 'session.ended'); await closed(host);
  assert.equal(controller.waiting(value => value.type === 'edge.line'), false);
});

test('Without touch-input-v1 it is not granted, and a malformed wish is refused', async t => {
  const f = await fixture(t); const host = await f.host(edgeHost);
  const { response } = await f.stream(host, { edgeGrabProtocol: 'edge-grab-v1' });
  assert.equal(response.body.edgeGrabProtocol, undefined);
  const refused = await f.connect({ touchInputProtocol: 'touch-input-v1', edgeGrabProtocol: 'edge-grab-v2' });
  assert.equal(refused.status, 400); assert.equal(refused.body.error?.code ?? refused.body.error, 'invalid_edge_grab_protocol');
});

test('What came of it passes the client diagnostics projection; places never do', () => {
  const counts = { samples: 10, edgeAsked: 12, edgeLines: 7, edgeLit: 5, edgeTaken: 3, edgePassed: 2, edgeMs: 140 };
  const report = safeClientDiagnosticReport({ protocol: 'client-diagnostics-v1', runId: 'e'.repeat(32), sequence: 1, version: null,
    events: [{ event: 'streamStats', time: '2027-01-02T12:00:00.000Z', values: { ...counts, edgeX: 0.5, left: 0.5 } }] });
  assert.deepEqual(report.events[0].values, counts);
});
