import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { penInputCapability, requestedPenInput, negotiatePenInput, validPenInput } from '../src/pen-input.mjs';
import { letsGo } from '../src/session-resume.mjs';
import { safeClientDiagnosticReport } from '../src/client-diagnostics.mjs';

// The negotiated pen (pen-input-v1): exact negotiation, strict relay
// validation and bounds, no injection while the output changes, a session
// that has touch but not the pen, and released peers that keep exactly
// today's behaviour. Real broker and WebSockets, fake Host/client.
const origin = 'https://pen-fixture.example';
const password = 'Pen-fixture-password-only!';
const machineUuid = '12345678-1234-1234-1234-123456789ad7';
const releasedHost = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true };
const penHost = { ...releasedHost, penInputProtocol: 'pen-input-v1' };
const touchOnlyHost = { ...releasedHost, touchInputProtocol: 'touch-input-v1' };
const bothHost = { ...penHost, touchInputProtocol: 'touch-input-v1' };
const resizingHost = { ...penHost, dynamicResolution: true, resizeProtocol: 'epoch-v1', monitors: [
  { id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }, { width: 1280, height: 720, refreshRate: 60 }] }] };
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1920, height: 1080, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
const pen = (phase, x = 0.5, y = 0.5, extra = {}) => ({ type: 'input', event: 'pen', phase, x, y, ...extra });
const touch = (...contacts) => ({ type: 'input', event: 'touch', contacts });

async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash, role: 'user' });
  store.syncProxmox([{ vmid: 187, node: 'pve', name: 'VM 187', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-187');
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
  const code = (await call('/admin/desktops/pve-187/enrollment', { ...admin, method: 'POST', data: {} })).body.code;
  const wsUrl = path => base.replace('http:', 'ws:') + path;
  async function host(capabilities) {
    const enrolled = await call('/hosts/enroll', { method: 'POST', data: { code, hostname: 'Fixture VM', machineUuid, version: '0.2.70' } });
    assert.equal(enrolled.status, 201);
    const ws = await socket(wsUrl('/api/v1/hosts/channel'), 'Host ' + enrolled.body.hostToken);
    ws.json({ type: 'host.capabilities', capabilities });
    assert.equal((await ws.take(value => value.type === 'host.capabilities.ack')).accepted, true);
    return ws;
  }
  const connect = extra => call('/desktops/pve-187/connect', { method: 'POST', token: alice, data: { mode: 'stream', ...extra } });
  const client = sessionId => socket(wsUrl('/api/v1/sessions/' + sessionId), 'Bearer ' + alice);
  async function stream(hostSocket, extra = {}) {
    const response = await connect(extra);
    assert.equal(response.status, 200, JSON.stringify(response.body));
    const controller = await client(response.body.sessionId);
    const start = await hostSocket.take(value => value.type === 'session.start');
    hostSocket.json({ ...streamInfo, ...(start.resizeProtocol ? { epoch: 0 } : {}) }); await controller.take(value => value.type === 'stream.info');
    return { response, controller, start, sessionId: response.body.sessionId };
  }
  return { call, alice, host, connect, client, stream };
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
      ws.queue = queue;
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
const isPen = item => item.type === 'input' && item.event === 'pen';
const isTouch = item => item.type === 'input' && item.event === 'touch';

test('Capability, request, negotiation and frame rules are exact', () => {
  assert.equal(penInputCapability(penHost), true);
  for (const value of [releasedHost, touchOnlyHost, { ...releasedHost, penInputProtocol: 'pen-input-v2' }, { ...releasedHost, penInputProtocol: true }, undefined, null])
    assert.equal(penInputCapability(value), false);
  assert.equal(requestedPenInput('stream', undefined), false);
  assert.equal(requestedPenInput('stream', 'pen-input-v1'), true);
  for (const [mode, protocol] of [['rdp', 'pen-input-v1'], ['stream', 'pen-input-v2'], ['stream', 'touch-input-v1'], ['stream', ''], ['stream', 1], ['stream', null], ['stream', true]])
    assert.equal(code(() => requestedPenInput(mode, protocol)), 'invalid_pen_input_protocol', `${mode} ${protocol}`);
  assert.equal(negotiatePenInput(true, { capabilities: penHost }, null), true);
  assert.equal(negotiatePenInput(false, { capabilities: penHost }, null), false, 'never granted unrequested');
  assert.equal(negotiatePenInput(true, { capabilities: releasedHost }, null), false, 'released Host: the pen stays a mouse, not refused');
  assert.equal(negotiatePenInput(true, { capabilities: touchOnlyHost }, null), false, 'a Host with touch is not a Host with the pen');
  assert.equal(negotiatePenInput(true, { capabilities: penHost }, [{ id: '0' }]), false, 'independent outputs keep pointer input');

  // Valid frames: every phase, the edges of the coordinate space, and each
  // optional field alone and together.
  for (const value of [pen('hover'), pen('down', 0, 0), pen('move', 1, 1), pen('up'), pen('out'), pen('cancel'),
    pen('down', 0.25, 0.75, { pressure: 0 }), pen('move', 0.5, 0.5, { pressure: 1 }), pen('move', 0.5, 0.5, { tiltX: -90, tiltY: 90 }),
    pen('hover', 0.5, 0.5, { tiltX: 0, tiltY: 0, barrel: true }), pen('down', 0.5, 0.5, { eraser: true, barrel: false }),
    pen('move', 0.123456789012345, 0.987654321098765, { pressure: 0.123456789012345, tiltX: -12.5, tiltY: 33.25, barrel: true, eraser: false })])
    assert.equal(validPenInput(value), true, JSON.stringify(value));
  // Invalid frames: phases, bounds, half a tilt, wrong types, extra or missing
  // fields, sampling.
  for (const value of [pen('press'), pen('DOWN'), pen(''), pen(1), pen('down', -0.01, 0.5), pen('down', 0.5, 1.01), pen('down', Infinity, 0.5), pen('down', NaN, 0.5), pen('down', '0.5', 0.5), pen('down', null, 0.5),
    pen('down', 0.5, 0.5, { pressure: 1.5 }), pen('down', 0.5, 0.5, { pressure: -0.1 }), pen('down', 0.5, 0.5, { pressure: '1' }), pen('down', 0.5, 0.5, { pressure: null }),
    pen('move', 0.5, 0.5, { tiltX: 10 }), pen('move', 0.5, 0.5, { tiltY: 10 }), pen('move', 0.5, 0.5, { tiltX: 91, tiltY: 0 }), pen('move', 0.5, 0.5, { tiltX: 0, tiltY: -90.5 }), pen('move', 0.5, 0.5, { tiltX: '0', tiltY: 0 }),
    pen('down', 0.5, 0.5, { barrel: 1 }), pen('down', 0.5, 0.5, { barrel: 'true' }), pen('down', 0.5, 0.5, { eraser: 0 }), pen('down', 0.5, 0.5, { eraser: null }),
    pen('down', 0.5, 0.5, { rotation: 90 }), pen('down', 0.5, 0.5, { id: 1 }), pen('down', 0.5, 0.5, { button: 'right' }),
    { ...pen('down'), sample: 1 }, { ...pen('down'), sessionId: 'x' }, { type: 'input', event: 'pen', phase: 'down', x: 0.5 }, { type: 'input', event: 'pen', x: 0.5, y: 0.5 },
    { type: 'input', event: 'move', phase: 'down', x: 0.5, y: 0.5 }, { type: 'pen', event: 'pen', phase: 'down', x: 0.5, y: 0.5 }, null, [], [pen('down')], 'pen'])
    assert.equal(validPenInput(value), false, JSON.stringify(value));
  // The largest valid frame stays far below the relay's 8 KiB control limit.
  const largest = pen('cancel', 0.123456789012345, 0.987654321098765, { pressure: 0.123456789012345, tiltX: -89.12345678901234, tiltY: -89.12345678901234, barrel: false, eraser: false });
  assert.equal(validPenInput(largest), true);
  assert.ok(Buffer.byteLength(JSON.stringify(largest)) < 512);
  // A pen frame sent while the Host was away is owed an input.reset when it
  // is back (what the pen did meanwhile is not replayed), as a touch frame is.
  assert.equal(letsGo(pen('move')), true);
  assert.equal(letsGo(pen('hover')), true);
});

test('A capable Host advertises it; the grant reaches the client and session.start; frames are forwarded exactly', async t => {
  const f = await fixture(t); const host = await f.host(penHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.penInputProtocol, 'pen-input-v1');
  const { response, controller, start } = await f.stream(host, { penInputProtocol: 'pen-input-v1' });
  assert.equal(response.body.penInputProtocol, 'pen-input-v1');
  assert.equal(start.penInputProtocol, 'pen-input-v1');
  const frames = [pen('hover', 0.2, 0.3, { tiltX: 10, tiltY: -20 }), pen('down', 0.2, 0.3, { pressure: 0.6, tiltX: 10, tiltY: -20 }),
    pen('move', 0.25, 0.35, { pressure: 0.8, barrel: true }), pen('up', 0.25, 0.35), pen('hover', 0.3, 0.4, { eraser: true }), pen('out', 0.3, 0.4), pen('cancel', 0.3, 0.4)];
  for (const frame of frames) {
    controller.json(frame);
    assert.deepEqual(await host.take(isPen), frame, 'forwarded unchanged, without a sample or sessionId');
  }
  // Mouse and keys keep working in the same session, in order.
  const move = { type: 'input', event: 'move', x: 0.5, y: 0.5 };
  controller.json(move); assert.deepEqual(await host.take(item => item.type === 'input'), move);
  // A malformed frame ends the session and reaches nothing.
  controller.json(pen('down', 2, 0.5));
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await host.take(value => value.type === 'input.reset');
  await closed(controller);
  assert.equal(host.queue.some(item => isPen(item) && item.x === 2), false);
});

test('Pen frames are not injected while the output changes; the change starts with input.reset', async t => {
  const f = await fixture(t); const host = await f.host(resizingHost);
  const { controller, start } = await f.stream(host, { penInputProtocol: 'pen-input-v1', resizeProtocol: 'epoch-v1' });
  assert.equal(start.penInputProtocol, 'pen-input-v1');
  controller.json(pen('down'));
  assert.equal((await host.take(isPen)).phase, 'down');
  controller.json({ type: 'stream.resize', width: 1280, height: 720, fps: 60, monitor: '0', requestId: 'pen-resize' });
  await controller.take(value => value.type === 'stream.resizing');
  await host.take(value => value.type === 'input.reset');
  const request = await host.take(value => value.type === 'stream.resize');
  controller.json(pen('move', 0.6, 0.6));
  controller.json({ type: 'ping', id: 'pen-barrier' }); await host.take(value => value.type === 'ping');
  assert.equal(host.queue.some(isPen), false, 'dropped during the change, the session stays');
  host.json({ ...streamInfo, width: 1280, height: 720, sourceWidth: 1280, sourceHeight: 720, sessionId: request.sessionId, requestId: request.requestId, resizeId: request.resizeId, epoch: request.epoch });
  await controller.take(value => value.type === 'stream.info');
  controller.json(pen('down', 0.4, 0.4));
  assert.deepEqual(await host.take(isPen), pen('down', 0.4, 0.4));
});

test('Ungranted sessions never carry the pen: released Host, unrequested, malformed, RDP', async t => {
  const f = await fixture(t); const host = await f.host(releasedHost);
  const inventory = await f.call('/desktops', { token: f.alice });
  assert.equal(inventory.body.desktops[0].host.capabilities.penInputProtocol, undefined);
  const released = await f.stream(host, { penInputProtocol: 'pen-input-v1' });
  assert.equal(released.response.body.penInputProtocol, undefined, 'requested from a released Host: not granted, not refused');
  assert.equal(released.start.penInputProtocol, undefined);
  released.controller.json(pen('down'));
  assert.equal((await released.controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await host.take(value => value.type === 'session.stop'); await closed(released.controller);
  assert.equal(host.queue.some(isPen), false, 'an ungranted pen never reaches the Host');
  const refused = await f.connect({ penInputProtocol: 'pen-input-v2' });
  assert.equal(refused.status, 400); assert.equal(refused.body.error.code, 'invalid_pen_input_protocol');
  // RDP is not offered: refused as such, so it never carries the pen.
  const rdp = await f.call('/desktops/pve-187/connect', { method: 'POST', token: f.alice, data: { mode: 'rdp', penInputProtocol: 'pen-input-v1' } });
  assert.equal(rdp.status, 409); assert.equal(rdp.body.error.code, 'rdp_not_supported'); assert.equal(rdp.body.penInputProtocol, undefined);
});

test('A capable Host without the client request keeps today\'s session.start', async t => {
  const f = await fixture(t); const host = await f.host(penHost);
  const { response, controller, start } = await f.stream(host, {});
  assert.equal(response.body.penInputProtocol, undefined);
  assert.equal(start.penInputProtocol, undefined);
  controller.json(pen('hover'));
  assert.equal((await controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(controller);
  assert.equal(host.queue.some(isPen), false);
});

test('Touch and the pen are granted apart: one does not carry the other', async t => {
  // A Host with touch only (every released Host with touch-input-v1): the app
  // asks for both and gets touch; a pen frame is refused there.
  const f = await fixture(t); const host = await f.host(touchOnlyHost);
  const one = await f.stream(host, { touchInputProtocol: 'touch-input-v1', penInputProtocol: 'pen-input-v1' });
  assert.equal(one.response.body.touchInputProtocol, 'touch-input-v1');
  assert.equal(one.response.body.penInputProtocol, undefined);
  assert.equal(one.start.touchInputProtocol, 'touch-input-v1');
  assert.equal(one.start.penInputProtocol, undefined);
  const finger = touch({ id: 0, phase: 'down', x: 0.5, y: 0.5 });
  one.controller.json(finger); assert.deepEqual(await host.take(isTouch), finger);
  one.controller.json(pen('down'));
  assert.equal((await one.controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(one.controller);
  assert.equal(host.queue.some(isPen), false);
});

test('A Host with both grants both; each frame keeps its own rules', async t => {
  const f = await fixture(t); const host = await f.host(bothHost);
  const both = await f.stream(host, { touchInputProtocol: 'touch-input-v1', penInputProtocol: 'pen-input-v1' });
  assert.equal(both.response.body.touchInputProtocol, 'touch-input-v1');
  assert.equal(both.response.body.penInputProtocol, 'pen-input-v1');
  assert.equal(both.start.touchInputProtocol, 'touch-input-v1');
  assert.equal(both.start.penInputProtocol, 'pen-input-v1');
  const finger = touch({ id: 0, phase: 'down', x: 0.5, y: 0.5 });
  both.controller.json(pen('hover', 0.1, 0.1)); assert.deepEqual(await host.take(isPen), pen('hover', 0.1, 0.1));
  both.controller.json(finger); assert.deepEqual(await host.take(isTouch), finger);
  both.controller.json(pen('down', 0.1, 0.1, { pressure: 0.5 })); assert.deepEqual(await host.take(isPen), pen('down', 0.1, 0.1, { pressure: 0.5 }));
  // A pen frame carrying a touch frame's field is not a pen frame.
  both.controller.json({ ...pen('move'), contacts: [] });
  assert.equal((await both.controller.take(value => value.type === 'session.ended')).reason, 'invalid_input');
  await closed(both.controller);
});

test('Pen diagnostics pass the client diagnostics projection; positions never do', () => {
  const report = safeClientDiagnosticReport({ protocol: 'client-diagnostics-v1', runId: 'c'.repeat(32), sequence: 1, version: null,
    events: [{ event: 'streamStats', time: '2026-12-30T12:00:00.000Z', values: { samples: 10, penInput: true, penFrames: 480, penStrokes: 3, penButtonStrokes: 2, penButtonLate: 1, systemKeys: 1, boardKeys: 40, boardKeysLeft: 2, padTurn: 2, penX: 0.5, penPressure: 0.7, futureField: 7 } }] });
  assert.deepEqual(report.events[0].values, { samples: 10, penInput: true, penFrames: 480, penStrokes: 3, penButtonStrokes: 2, penButtonLate: 1, systemKeys: 1, boardKeys: 40, boardKeysLeft: 2, padTurn: 2 });
});
