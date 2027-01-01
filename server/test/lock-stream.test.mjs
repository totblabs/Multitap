// lock-stream-v1 (lock-stream.mjs): a locked desktop, PC or VM, is streamed, its lock screen first. Real broker and
// WebSockets, memory Store; the Host, the client and Proxmox are this test's own. No Windows, no real credential.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { once } from 'node:events';
import { randomBytes, randomUUID } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { devicePolicyKeys } from '../src/device-policy.mjs';
import { clipboardPolicyKeys } from '../src/clipboard-policy.mjs';
import { lockStreamReport, lockStreamUpdate } from '../src/lock-stream.mjs';
import { requests, options as trackOptions, packet, info, acknowledgement } from './track-fixture.mjs';

const origin = 'https://lock-stream-fixture.example', vm = 'pve-910', pc = 'pc-a1234567-89ab-cdef-8123-0123456789a1';
const type = name => value => !Buffer.isBuffer(value) && value.type === name;
const until = async (check, label) => { for (let i = 0; i < 400; i++) { const value = await check(); if (value) return value; await delay(5); } assert.fail('Timed out: ' + label); };
const monitor = { id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }] };
// What does not depend on the lock, in every report.
const always = { service: true, startPrimaryProtocol: 'start-primary-v1', sessionStopProtocol: 'stop-v1', keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1', cursorProtocol: 'cursor-v1', textInputProtocol: 'text-input-v1',
  printProtocol: 'print-v1', usbProtocol: 'usb-v1', consoleRecoverySupported: true, consoleRecoveryAvailable: false };
// What an unlocked Host says and a locked one cannot.
const unlockedFields = { interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true, clipboard: true, clipboardSync: true, dynamicResolution: true, viewportProvisioning: true, viewportFailureReason: 'none',
  resizeProtocol: 'epoch-v1', resizeAcceptProtocol: 'resize-accept-v1', initialViewportProtocol: 'epoch-v1', viewportEncoderLimitsProtocol: 'separate-v1', streamProfileProtocol: 'console-profile-v1', streamProfileViewportProtocol: 'epoch-v1', driveProtocol: 'drive-v1', driveFs: true, maxStreamFps: 120, monitors: [monitor] };
const open = { ...always, ...unlockedFields, consoleRecoveryReason: 'console_ready' };
// A locked Host of before (1.1.121): nothing to stream, and why.
const lockedBefore = { ...always, interactiveSession: false, streaming: false, virtualDisplayReady: false, virtualMonitorControl: false, clipboard: false, clipboardSync: false, viewportFailureReason: 'no_interactive_session', monitors: [], consoleRecoveryReason: 'windows_session_locked' };
const lockStream = (capabilities = unlockedFields, more = {}) => ({ protocol: 'lock-stream-v1', ...(capabilities ? { capabilities } : {}), ...more });
const locked = { ...lockedBefore, lockStream: lockStream() };
const twoOutputs = { ...open, videoTrackProtocol: 'tracks-v1', trackViewportProvisioning: true, viewportEncoderLimitsProtocol: undefined, monitors: requests.map(t => ({ id: t.id, width: t.width, height: t.height, primary: t.id === '0', modes: [{ width: 1920, height: 1080, refreshRate: 60 }] })) };
const hello = (more = { lockStreamProtocol: 'lock-stream-v1' }) => ({ type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [], ...more });
const request = { mode: 'stream', options: { maxWidth: 2560, maxHeight: 1440, fps: 60, bitrate: 8000000, audio: true, monitor: '0' }, resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', initialViewport: { monitor: '0', width: 2560, height: 1440, fps: 60 },
  viewportEncoderLimitsProtocol: 'separate-v1', clipboardProtocol: 'clipboard-sync-v1', textInputProtocol: 'text-input-v1', printProtocol: 'print-v1', usbProtocol: 'usb-v1', driveProtocol: 'drive-v1', driveFs: true };
const asking = { ...request, lockStreamProtocol: 'lock-stream-v1', sessionResumeProtocol: 'session-resume-v1' };

async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), now = Date.now(), tokens = {}, hosts = { [vm]: newToken(), [pc]: newToken() };
  for (const name of ['alice', 'bobby']) { store.addUser({ name, passwordHash: 'synthetic-only' }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), now, 3600000, 'client'); }
  store.syncProxmox([{ vmid: 910, node: 'pve', name: 'VM 910', status: 'running' }], 'fixture');
  const uuids = { [vm]: '12345678-1234-1234-1234-123456789af2', [pc]: 'a1234567-89ab-cdef-8123-0123456789b0' };
  const code = newToken(); store.issueEnrollment(vm, uuids[vm], tokenHash(code), 'fixture'); store.consumeEnrollment(tokenHash(code), uuids[vm], { hostname: 'VM', version: '9.0.0', tokenHash: tokenHash(hosts[vm]) });
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,'TOWER','pc','fixture','Windows',1,?)").run(pc, now);
  const hostId = randomUUID(); store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(hostId, pc, tokenHash(hosts[pc]), 'tower', uuids[pc], '9.0.0', now);
  store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(pc, hostId, uuids[pc], now, 'fixture');
  store.replaceVmAssignments('alice', [vm, pc], 'fixture');
  const all = keys => Object.fromEntries(keys.map(key => [key, true]));
  for (const id of [vm, pc]) store.updateAssignmentPolicy('alice', id, { devicePolicy: all(devicePolicyKeys), clipboardPolicy: all(clipboardPolicyKeys) }, 'fixture');
  const proxmox = { asked: 0, identity: { machineUuid: uuids[vm], model: 'std' }, inventory: async () => [{ vmid: 910, node: 'pve', name: 'VM 910', status: 'running' }], machineIdentity: async () => ({ machineUuid: uuids[vm] }), consoleIdentity: async () => { proxmox.asked++; return proxmox.identity; } };
  // A server that knows its Proxmox: what names the VM's own display is read and, unlocked, goes with the start.
  const connected = () => store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.example', tokenId: 'fixture@pve!fixture', secret: 'isolated-fixture-only' }), 'fixture');
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { authorizationMs: 20, heartbeatMs: 10000 }, logger: { error: value => assert.fail(JSON.stringify(value)) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${server.address().port}`, peers = [];
  t.after(async () => { for (const ws of peers) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const call = async (path, { method = 'GET', data, as = 'alice' } = {}) => { const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens[as], ...(method === 'GET' ? {} : { 'Content-Type': 'application/json', Origin: origin }) }, body: data === undefined ? undefined : JSON.stringify(data) }); return { status: response.status, body: await response.json() }; };
  async function socket(path, authorization, headers = {}) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + path, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false }); peers.push(ws);
    ws.messages = []; let read = 0; const queue = []; ws.on('error', () => {});
    ws.on('message', (data, binary) => { const value = binary ? data : JSON.parse(data.toString('utf8')); ws.messages.push(value); queue.push(value); });
    ws.ended = new Promise(resolve => ws.on('close', (code, reason) => resolve([code, String(reason)])));
    ws.take = (check, label = 'a message') => until(() => { const index = queue.findIndex(check); return index < 0 ? null : queue.splice(index, 1)[0]; }, label);
    ws.json = value => ws.send(JSON.stringify(value));
    ws.all = name => ws.messages.filter(type(name));
    await once(ws, 'open'); void read; return ws;
  }
  async function host({ id = pc, capabilities = locked, said = hello() } = {}) {
    const ws = await socket('/api/v1/hosts/channel', 'Host ' + hosts[id], { 'X-Multitap-Host-Protocol': 'capabilities-v1' });
    ws.tell = async value => { ws.json({ type: 'host.capabilities', capabilities: value }); return (await ws.take(type('host.capabilities.ack'), 'the ack')).accepted; };
    if (said) ws.json(said);
    assert.equal(await ws.tell(capabilities), true);
    return ws;
  }
  const listed = async (id = pc) => (await call('/desktops')).body.desktops.find(row => row.id === id);
  const connect = (data = asking, id = pc, as = 'alice') => call(`/desktops/${id}/connect`, { method: 'POST', data, as });
  const client = (id, headers = {}) => socket('/api/v1/sessions/' + id, 'Bearer ' + tokens.alice, headers);
  const picture = (epoch, mark) => { const bytes = Buffer.alloc(32); bytes[0] = 1; bytes[1] = 1; bytes.writeUInt16LE(epoch, 2); bytes[12] = mark; return bytes; };
  // A stream with its first picture.
  async function streaming(line, data = asking, id = pc) {
    const granted = await connect(data, id); assert.equal(granted.status, 200, JSON.stringify(granted.body));
    const viewer = await client(granted.body.sessionId), start = await line.take(type('session.start'), 'the start'), at = start.initialViewport;
    const shown = (w, h, more = {}) => ({ type: 'stream.info', codec: 'h264', width: w, height: h, sourceWidth: w, sourceHeight: h, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: true }, sessionId: start.sessionId, ...more });
    line.json(shown(at.width, at.height, { requestId: at.requestId, resizeId: at.resizeId, epoch: 1 })); await viewer.take(type('stream.info'), 'the first info');
    line.send(picture(1, 1)); await viewer.take(Buffer.isBuffer, 'the first picture');
    const lock = state => line.json({ type: 'stream.lock', sessionId: start.sessionId, state });
    return { id: start.sessionId, grant: granted.body, viewer, start, lock, shown };
  }
  return { store, relay: server.relay, call, socket, host, hosts, listed, connect, client, streaming, picture, tokens, proxmox, connected, uuids };
}
const refusal = result => [result.status, result.body.error?.code, result.body.error?.details?.reason ?? result.body.error?.reason];

test('A locked PC whose Host streams its lock screen is ready, says that it is locked, and its stream starts like any other', async t => {
  const f = await fixture(t), host = await f.host(), row = await f.listed();
  assert.equal(row.canConnect, true); assert.equal(row.connectionModes.stream, true);
  assert.equal(row.host.capabilities.windowsLocked, true); assert.equal(row.host.capabilities.lockStreamProtocol, 'lock-stream-v1'); assert.equal('lockStream' in row.host.capabilities, false);
  // What a released app reads: an unlocked PC with one display.
  assert.equal(row.host.capabilities.interactiveSession, true); assert.equal(row.host.capabilities.virtualDisplayReady, true); assert.equal(row.display.supported, true); assert.equal(row.display.activeCount, 1); assert.equal(row.host.capabilities.viewportFailureReason, undefined);
  const s = await f.streaming(host);
  assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1'); assert.equal(s.grant.lockStreamProtocol, 'lock-stream-v1'); assert.equal('hasConsole' in s.start, false, 'a PC has none');
  assert.deepEqual([s.start.initialViewport.width, s.start.initialViewport.height], [2560, 1440]);
  // Every grant is the one that holds after the unlock: none is given again later.
  for (const name of ['clipboardWebSocketUrl', 'printWebSocketUrl', 'usbWebSocketUrl', 'driveWebSocketUrl']) assert.equal(typeof s.grant[name], 'string', name);
  assert.equal(s.grant.clipboardSync, true); assert.equal(s.grant.textInputProtocol, 'text-input-v1'); assert.equal(s.grant.driveFs, true); assert.equal(s.grant.viewportProvisioning, true);
  s.viewer.json({ type: 'input', event: 'key', vk: 13, scan: 28, down: true, extended: false }); assert.equal((await host.take(type('input'), 'the key')).vk, 13);
  // The person unlocks it: the same session, the Host's ordinary report again.
  for (const state of ['locked', 'unlocked', 'ready']) { s.lock(state); assert.deepEqual(await s.viewer.take(type('stream.lock'), state), { type: 'stream.lock', sessionId: s.id, state }); }
  await host.tell(open); await delay(60); assert.equal(f.relay.sessions.has(s.id), true); assert.equal((await f.listed()).host.capabilities.windowsLocked, undefined);
});

// What keeps a VM's display apart from the stream's: only an unlocked Windows can take it (the Host refuses a locked start that names it).
const proof = (id, f) => ({ protocol: 'console-profile-v1', sessionId: id, machineUuid: f.uuids[vm], model: 'std' });

test('A locked VM is connected to like a locked PC: ready, its Console still offered, and a start that names no display of Proxmox\'s', async t => {
  const f = await fixture(t); f.connected(); const host = await f.host({ id: vm }), row = await f.listed(vm);
  assert.equal(row.canConnect, true); assert.equal(row.connectionModes.stream, true); assert.equal(row.desktopState?.code ?? 'ready', 'ready');
  assert.equal(row.host.capabilities.windowsLocked, true); assert.equal(row.host.capabilities.lockStreamProtocol, 'lock-stream-v1'); assert.equal('lockStream' in row.host.capabilities, false); assert.equal(row.host.capabilities.interactiveSession, true);
  assert.deepEqual([row.consoleWebViewProtocol, row.consoleBrowserProtocol, row.consolePreparation.reason], ['console-webview-v1', 'console-browser-v1', 'windows_session_locked'], 'the Console as ever');
  const s = await f.streaming(host, asking, vm);
  assert.equal(s.grant.lockStreamProtocol, 'lock-stream-v1'); assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1'); assert.equal('consoleProfile' in s.start, false); assert.equal(f.proxmox.asked, 1, 'whose VM it is was still asked'); assert.equal(s.start.hasConsole, true, 'the Host names the Console in its notices');
  s.viewer.json({ type: 'input', event: 'key', vk: 13, scan: 28, down: true, extended: false }); assert.equal((await host.take(type('input'), 'the key')).vk, 13);
  for (const state of ['locked', 'unlocked', 'ready']) { s.lock(state); assert.deepEqual(await s.viewer.take(type('stream.lock'), state), { type: 'stream.lock', sessionId: s.id, state }); }
  await host.tell(open); await delay(60); assert.equal(f.relay.sessions.has(s.id), true); assert.equal((await f.listed(vm)).host.capabilities.windowsLocked, undefined);
});

test('An unlocked VM starts as ever, with the marker beside it, and a lock during its stream does not end it', async t => {
  const f = await fixture(t); f.connected(); const host = await f.host({ id: vm, capabilities: open }), s = await f.streaming(host, asking, vm);
  assert.deepEqual(s.start.consoleProfile, proof(s.id, f)); assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1'); assert.equal(s.grant.lockStreamProtocol, 'lock-stream-v1'); assert.equal(s.start.hasConsole, true);
  s.lock('locked'); await host.tell(locked); await delay(80); assert.equal(f.relay.sessions.has(s.id), true); assert.equal((await s.viewer.take(type('stream.lock'), 'the lock')).state, 'locked');
  const resize = async requestId => { s.viewer.json({ type: 'stream.resize', requestId, width: 1920, height: 1080, fps: 60, monitor: '0' }); return host.take(type('stream.resize'), 'the size'); };
  const first = await resize('while-locked'); host.json({ type: 'stream.resize.failed', sessionId: s.id, requestId: first.requestId, resizeId: first.resizeId, epoch: first.epoch, reason: 'desktop_unavailable', unchanged: true });
  assert.deepEqual(await s.viewer.take(type('stream.resize.failed'), 'the refusal'), { type: 'stream.resize.failed', requestId: 'while-locked', reason: 'desktop_unavailable', unchanged: true });
  s.lock('unlocked'); s.lock('ready'); await host.tell(open);
  const again = await resize('after-it'); host.json({ type: 'stream.resize.accepted', sessionId: s.id, requestId: again.requestId, resizeId: again.resizeId, epoch: again.epoch }); await s.viewer.take(type('stream.resizing'), 'the change');
  host.json(s.shown(1920, 1080, { requestId: again.requestId, resizeId: again.resizeId, epoch: again.epoch })); assert.equal((await s.viewer.take(type('stream.info'), 'the new size')).width, 1920);
});

test('A VM whose display did not come after the unlock is asked for it again by a new size, like a PC', async t => {
  const f = await fixture(t); f.connected(); const host = await f.host({ id: vm }), s = await f.streaming(host, asking, vm); s.lock('locked'); s.lock('unlocked'); s.lock('display_failed');
  await host.tell({ ...always, interactiveSession: true, streaming: false, virtualDisplayReady: false, virtualMonitorControl: false, clipboard: false, clipboardSync: false, dynamicResolution: false, viewportProvisioning: false, viewportFailureReason: 'virtual_display_inactive', consoleRecoveryReason: 'console_ready', monitors: [] });
  await until(() => f.relay.sessions.get(s.id).lock.state === 'display_failed', 'the word');
  s.viewer.json({ type: 'stream.resize', requestId: 'again', width: 1920, height: 1080, fps: 60, monitor: '0' }); const asked = await host.take(type('stream.resize'), 'the size at the Host');
  const named = { sessionId: s.id, requestId: asked.requestId, resizeId: asked.resizeId, epoch: asked.epoch };
  host.json({ type: 'stream.resize.accepted', ...named }); await s.viewer.take(type('stream.resizing'), 'the change'); s.lock('ready'); await host.tell(open);
  host.json(s.shown(1920, 1080, named)); assert.equal((await s.viewer.take(type('stream.info'), 'the new size')).width, 1920);
});

test('A VM that Proxmox says is another one is not streamed while locked either; a Proxmox that says nothing keeps nobody out', async t => {
  const f = await fixture(t); f.connected(); const host = await f.host({ id: vm });
  f.proxmox.identity = { machineUuid: '99999999-1234-1234-1234-123456789af2', model: 'std' };
  const granted = await f.connect(asking, vm), viewer = await f.client(granted.body.sessionId); assert.equal((await viewer.take(type('stream.unavailable'), 'the refusal')).reason, 'host_machine_mismatch'); assert.equal(host.all('session.start').length, 0);
  const two = await fixture(t), other = await two.host({ id: vm }), s = await two.streaming(other, asking, vm); assert.equal(two.proxmox.asked, 0); assert.equal('consoleProfile' in s.start, false); assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1');
});

test('A released app connects to a locked VM too, and a VM that cannot be unlocked in the stream keeps its Console only', async t => {
  const f = await fixture(t), host = await f.host({ id: vm }), s = await f.streaming(host, request, vm);
  assert.equal(s.grant.lockStreamProtocol, undefined); assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1'); s.lock('locked'); s.lock('unlocked'); host.json({ type: 'pong', id: 'after' }); await s.viewer.take(type('pong'), 'what comes after'); assert.deepEqual(s.viewer.all('stream.lock'), []);
  for (const [why, report, said] of [['a Host from before it', lockedBefore, hello({})], ['only Ctrl+Alt+Del opens it', { ...lockedBefore, lockStream: lockStream(null, { reason: 'needs_sas' }) }, hello()], ['signed out', { ...locked, consoleRecoveryReason: 'windows_login_required' }, hello()]]) {
    const one = await fixture(t); await one.host({ id: vm, capabilities: report, said }); const row = await one.listed(vm);
    assert.equal(row.canConnect, false, why); assert.equal(row.host.capabilities.windowsLocked, undefined, why); assert.equal(row.host.capabilities.interactiveSession, false, why); assert.equal(row.consoleWebViewProtocol, 'console-webview-v1', why); assert.equal(row.consolePreparation.reason, report.consoleRecoveryReason, why);
    assert.deepEqual(refusal(await one.connect(asking, vm)), [409, 'stream_unavailable', 'no_interactive_session'], why);
  }
});

test('Two monitors of a VM: not while locked; unlocked they start without the marker, and the Host alone says how a lock ends them', async t => {
  const f = await fixture(t), plain = { ...twoOutputs }; for (const key of ['streamProfileProtocol', 'streamProfileViewportProtocol']) delete plain[key];
  const ask = { mode: 'stream', options: trackOptions, mediaProtocol: 'tracks-v1', tracks: requests, lockStreamProtocol: 'lock-stream-v1' }, host = await f.host({ id: vm });
  assert.deepEqual(refusal(await f.connect(ask, vm)).slice(0, 2), [409, 'track_streaming_unavailable']);
  const count = await f.call(`/desktops/${vm}/display`, { method: 'POST', data: { count: 2 } }); assert.deepEqual([count.status, count.body.error?.code], [409, 'display_control_unavailable']); assert.deepEqual(host.all('host.display.configure'), []);
  await host.tell(plain); const granted = await f.connect(ask, vm); assert.equal(granted.status, 200, JSON.stringify(granted.body)); assert.equal(granted.body.lockStreamProtocol, 'lock-stream-v1');
  const viewer = await f.client(granted.body.sessionId), start = await host.take(type('session.start'), 'the start'), tunnel = await f.socket(new URL(start.tunnelUrl).pathname, 'Host ' + f.hosts[vm]);
  assert.equal('lockStreamProtocol' in start, false, 'with it Host 1.1.123 would only take the PC\'s words for a security prompt'); assert.equal('hasConsole' in start, false); const metadata = info(start.sessionId); tunnel.json(metadata); await viewer.take(type('stream.tracks.info'), 'the outputs');
  for (const track of ['0', '1']) { tunnel.send(packet({ track, pts: 1 })); await viewer.take(Buffer.isBuffer, 'a picture'); } viewer.json(acknowledgement(metadata)); await tunnel.take(type('stream.tracks.ready'), 'ready');
  await host.tell(locked); await delay(120); assert.equal(f.relay.sessions.has(start.sessionId), true, 'the report of a locked Windows names one output');
  host.json({ type: 'stream.unavailable', sessionId: start.sessionId, reason: 'no_interactive_session' }); assert.equal((await viewer.take(type('stream.unavailable'), 'the end')).reason, 'no_interactive_session');
});

test('Hosts that cannot do it, and a lock screen that cannot be shown, stay as they were: locked, no stream', async t => {
  const f = await fixture(t), host = await f.host({ capabilities: lockedBefore, said: hello({ force: 'pc-power-force-v1' }) });
  const as = async why => { const row = await f.listed(); assert.equal(row.canConnect, false, why); assert.equal(row.host.capabilities.windowsLocked, undefined, why); assert.equal(row.host.capabilities.interactiveSession, false, why); assert.equal(row.consolePreparation.reason, 'windows_session_locked', why);
    assert.deepEqual(refusal(await f.connect(request)), [409, 'stream_unavailable', 'no_interactive_session'], why); };
  await as('a Host from before it'); assert.equal((await f.listed()).host.capabilities.lockStreamProtocol, undefined);
  for (const [why, value] of [['only Ctrl+Alt+Del opens it', lockStream(null, { reason: 'needs_sas' })], ['no display', lockStream(null, { reason: 'display_unavailable' })], ['a reason of later', lockStream(null, { reason: 'something_new' })], ['another protocol', { ...lockStream(), protocol: 'lock-stream-v2' }],
    ['no fields', lockStream('everything')], ['a field that is wrong', lockStream({ ...unlockedFields, monitors: 'all' })], ['not a stream', lockStream({ ...unlockedFields, streaming: false })], ['a list', [lockStream()]], ['nothing', null]]) {
    assert.equal(await host.tell({ ...lockedBefore, lockStream: value }), true, why); await as(why);
  }
  // Signed out is not locked, whatever is said beside it.
  await host.tell({ ...locked, consoleRecoveryReason: 'windows_login_required' }); assert.equal((await f.listed()).canConnect, false);
  await host.tell(locked); assert.equal((await f.listed()).canConnect, true);
});

test('A PC has no Console, also with a Host of before that still offers its lock screen as one', async t => {
  const f = await fixture(t);
  // What Host 1.1.121 says: the field is taken and means nothing, and nothing is asked of that Host.
  const host = await f.host({ capabilities: lockedBefore, said: hello({ force: 'pc-power-force-v1', lockConsole: 'lock-console-v1' }) });
  await f.host({ id: vm, capabilities: lockedBefore });
  const row = await f.listed(), own = await f.listed(vm);
  assert.deepEqual([row.consoleWebViewProtocol, row.consoleBrowserProtocol, row.consoleRelayProtocol], [undefined, undefined, undefined]);
  assert.equal(row.canConnect, false); assert.equal(row.consolePreparation.reason, 'windows_session_locked');
  assert.deepEqual([own.consoleWebViewProtocol, own.consoleBrowserProtocol], ['console-webview-v1', 'console-browser-v1'], 'a locked VM keeps its own');
  for (const profile of ['novnc', 'native']) await assert.rejects(f.relay.console.create(f.store.findUser('alice'), tokenHash(f.tokens.alice), pc, { profile }), error => error.status === 404 && error.code === 'desktop_not_found', profile);
  await delay(40); assert.equal(host.messages.some(value => String(value.type).includes('lock-console')), false); assert.equal(host.readyState, WebSocket.OPEN);
  // Its forced restart is still the way out.
  assert.equal(f.relay.hosts.get(pc).powerForce, true);
});

test('The list says where a newer Host is what a locked PC lacks, and only there', async t => {
  const f = await fixture(t); let newest = '1.1.123'; f.relay.hostUpdate.releases = async () => ({ latest: newest ? { version: newest } : null, all: [] });
  const said = async (id = pc) => (await f.listed(id)).hostUpdate.streamsLocked;
  assert.equal(await said(), undefined, 'a PC that is away');
  const before = await f.host({ capabilities: lockedBefore, said: hello({}) }); assert.equal(await said(), true);
  for (const [version, expected] of [['1.1.122', undefined], [null, undefined], ['1.2.0', true]]) { newest = version; assert.equal(await said(), expected, String(version)); }
  await f.host({ id: vm, capabilities: lockedBefore, said: null }); assert.equal(await said(vm), undefined, 'a VM has its Console meanwhile');
  before.terminate(); await until(() => !f.relay.hosts.has(pc), 'the older Host to be gone'); await f.host(); assert.equal(await said(), undefined, 'one that has it');
  assert.equal(lockStreamUpdate('pc', { lockStream: false }, '1.1.123'), true); assert.equal(lockStreamUpdate('pc', undefined, '1.1.123'), false);
});

test('Only the fields a lock changes are taken from it', () => {
  const host = {}, seen = [], read = value => { seen.push(value); return { read: true }; };
  const report = { ...locked, secureDesktop: true, thumbnailPrivacy: { protocol: 'thumbnail-privacy-v1', epoch: 'a'.repeat(32), allowed: true }, lockStream: lockStream({ ...unlockedFields, service: false, consoleRecoveryReason: 'console_ready', videoTrackProtocol: 'tracks-v1', windowsLocked: false }) };
  assert.deepEqual(lockStreamReport(host, report, read), { read: true, windowsLocked: true }); assert.equal(host.lockStream, true);
  const [laid] = seen; assert.equal(laid.service, true); assert.equal(laid.consoleRecoveryReason, 'windows_session_locked'); assert.equal(laid.videoTrackProtocol, undefined); assert.equal(laid.secureDesktop, undefined);
  assert.equal(laid.thumbnailPrivacy, undefined, 'a locked Windows gives no preview'); assert.equal(laid.streaming, true); assert.equal(laid.usbProtocol, 'usb-v1');
});

test('The marker goes to a Host that knows it, locked or not; a Host from before it never sees a word of this', async t => {
  const f = await fixture(t);
  for (const [said, capabilities, expected] of [[hello(), open, 'lock-stream-v1'], [hello({}), open, undefined], [null, locked, 'lock-stream-v1'], [hello({ lockStreamProtocol: 'lock-stream-v2' }), open, undefined]]) {
    const host = await f.host({ said, capabilities }); if (said) await until(() => f.relay.hosts.get(pc).pcPower, 'the hello');
    const granted = await f.connect(); assert.equal(granted.status, 200, JSON.stringify(granted.body)); assert.equal(granted.body.lockStreamProtocol, expected);
    await f.client(granted.body.sessionId); assert.equal((await host.take(type('session.start'), 'the start')).lockStreamProtocol, expected);
    host.terminate(); await until(() => !f.relay.hosts.has(pc) && !f.relay.sessions.size, 'the Host to be gone');
  }
});

test('A released app gets the stream and the lock screen in it, and no message it does not know', async t => {
  const f = await fixture(t), host = await f.host(), s = await f.streaming(host, request);
  assert.equal(s.grant.lockStreamProtocol, undefined); assert.equal(s.start.lockStreamProtocol, 'lock-stream-v1');
  s.lock('locked'); s.lock('unlocked'); s.lock('ready'); host.json({ type: 'pong', id: 'after' }); await s.viewer.take(type('pong'), 'what comes after');
  assert.deepEqual(s.viewer.all('stream.lock'), []); assert.equal(f.relay.sessions.has(s.id), true);
  assert.equal((await f.connect({ ...request, lockStreamProtocol: 'lock-stream-v2' })).body.error.code, 'invalid_lock_stream_protocol');
});

test('A lock during a stream does not end it, and its sizes and its clipboard go by what the Host says beside the lock', async t => {
  const f = await fixture(t), host = await f.host({ capabilities: open }), s = await f.streaming(host);
  s.lock('locked'); await host.tell(locked); await delay(80); assert.equal(f.relay.sessions.has(s.id), true); assert.equal((await s.viewer.take(type('stream.lock'), 'the lock')).state, 'locked');
  const resize = async requestId => { s.viewer.json({ type: 'stream.resize', requestId, width: 1920, height: 1080, fps: 60, monitor: '0' }); return host.take(type('stream.resize'), 'the size'); };
  // Refused while locked with nothing changed: the client hears why, and the stream goes on at its size.
  const first = await resize('while-locked'); host.json({ type: 'stream.resize.failed', sessionId: s.id, requestId: first.requestId, resizeId: first.resizeId, epoch: first.epoch, reason: 'desktop_unavailable', unchanged: true });
  assert.deepEqual(await s.viewer.take(type('stream.resize.failed'), 'the refusal'), { type: 'stream.resize.failed', requestId: 'while-locked', reason: 'desktop_unavailable', unchanged: true }); assert.equal(f.relay.sessions.has(s.id), true);
  s.lock('unlocked'); s.lock('ready'); await host.tell(open);
  const again = await resize('after-it'); host.json({ type: 'stream.resize.accepted', sessionId: s.id, requestId: again.requestId, resizeId: again.resizeId, epoch: again.epoch }); await s.viewer.take(type('stream.resizing'), 'the change');
  host.json(s.shown(1920, 1080, { requestId: again.requestId, resizeId: again.resizeId, epoch: again.epoch })); assert.equal((await s.viewer.take(type('stream.info'), 'the new size')).width, 1920);
});

test('After an unlock that gave the stream no display of its own, a new size still reaches the Host, which tries that again', async t => {
  const f = await fixture(t), host = await f.host(), s = await f.streaming(host);
  s.lock('locked'); s.lock('unlocked'); s.lock('display_failed');
  // What the Host says of itself then: in use, and no display that could take a size.
  const failed = { ...always, interactiveSession: true, streaming: false, virtualDisplayReady: false, virtualMonitorControl: false, clipboard: false, clipboardSync: false, dynamicResolution: false, viewportProvisioning: false, viewportFailureReason: 'virtual_display_inactive', consoleRecoveryReason: 'console_ready', monitors: [] };
  await host.tell(failed); await until(() => f.relay.sessions.get(s.id).lock.state === 'display_failed', 'the word');
  const asked = async requestId => { s.viewer.json({ type: 'stream.resize', requestId, width: 1920, height: 1080, fps: 60, monitor: '0' }); return host.take(type('stream.resize'), 'the size at the Host'); };
  const named = value => ({ sessionId: s.id, requestId: value.requestId, resizeId: value.resizeId, epoch: value.epoch });
  // Too early for another try: nothing changed, and the stream goes on.
  const first = await asked('first'); assert.equal(first.resizeAcceptProtocol, 'resize-accept-v1'); host.json({ type: 'stream.resize.failed', ...named(first), reason: 'desktop_unavailable', unchanged: true });
  assert.deepEqual(await s.viewer.take(type('stream.resize.failed'), 'the no'), { type: 'stream.resize.failed', requestId: 'first', reason: 'desktop_unavailable', unchanged: true }); assert.equal(f.relay.sessions.has(s.id), true); assert.equal(s.viewer.all('stream.resizing').length, 0);
  f.relay.sessions.get(s.id).resizeWindow -= 2000;
  // Later it tries: first the word, so that the client takes the same refusal for what it is, then the display, with no answer held back for it.
  const second = await asked('second'); s.lock('unlocked'); host.json({ type: 'stream.resize.failed', ...named(second), reason: 'desktop_unavailable', unchanged: true });
  await s.viewer.take(value => value.type === 'stream.resize.failed' && value.requestId === 'second', 'the no of that one'); const heard = s.viewer.messages.filter(value => value.type === 'stream.lock' || value.type === 'stream.resize.failed').map(value => value.state ?? value.requestId);
  assert.deepEqual(heard, ['locked', 'unlocked', 'display_failed', 'first', 'unlocked', 'second']); assert.equal(f.relay.sessions.get(s.id).resize, null);
  await host.tell(open); s.lock('ready'); await until(() => f.relay.sessions.get(s.id).lock.state === 'ready', 'its display');
  const again = await asked('again'); host.json({ type: 'stream.resize.accepted', ...named(again) }); await s.viewer.take(type('stream.resizing'), 'the change');
  host.json(s.shown(1920, 1080, named(again))); assert.equal((await s.viewer.take(type('stream.info'), 'the new size')).width, 1920);
  // Only such a stream: with the same report and no such word the broker answers by itself, as ever.
  const two = await fixture(t), other = await two.host({ capabilities: open }), plain = await two.streaming(other); await other.tell(failed);
  plain.viewer.json({ type: 'stream.resize', requestId: 'plain', width: 1920, height: 1080, fps: 60, monitor: '0' });
  assert.equal((await plain.viewer.take(type('stream.resize.failed'), 'the broker\'s no')).reason, 'dynamic_resolution_unavailable'); assert.equal(other.all('stream.resize').length, 0);
});

test('A lock during a stream of two monitors does not end it either; before this it did', async t => {
  const f = await fixture(t);
  const begin = async said => {
    const host = await f.host({ capabilities: twoOutputs, said });
    const granted = await f.connect({ mode: 'stream', options: trackOptions, mediaProtocol: 'tracks-v1', tracks: requests, ...(said.lockStreamProtocol ? { lockStreamProtocol: 'lock-stream-v1' } : {}) }); assert.equal(granted.status, 200, JSON.stringify(granted.body));
    const viewer = await f.client(granted.body.sessionId), start = await host.take(type('session.start'), 'the start'), tunnel = await f.socket(new URL(start.tunnelUrl).pathname, 'Host ' + f.hosts[pc]);
    assert.equal(start.lockStreamProtocol, said.lockStreamProtocol); const metadata = info(start.sessionId); tunnel.json(metadata); await viewer.take(type('stream.tracks.info'), 'the outputs');
    for (const track of ['0', '1']) { tunnel.send(packet({ track, pts: 1 })); await viewer.take(Buffer.isBuffer, 'a picture'); }
    viewer.json(acknowledgement(metadata)); await tunnel.take(type('stream.tracks.ready'), 'ready'); return { host, viewer, tunnel, id: start.sessionId };
  };
  const s = await begin(hello()); await s.host.tell(locked); await delay(120); assert.equal(f.relay.sessions.has(s.id), true, 'the report of a locked Windows names one output');
  s.host.json({ type: 'stream.lock', sessionId: s.id, state: 'locked' }); assert.equal((await s.viewer.take(type('stream.lock'), 'the lock')).state, 'locked');
  s.host.json({ type: 'stream.lock', sessionId: s.id, state: 'unlocked' }); assert.equal((await s.viewer.take(type('stream.lock'), 'the unlock')).state, 'unlocked');
  // The displays come back one after the other.
  await s.host.tell({ ...twoOutputs, virtualDisplayReady: false, streaming: false, videoTrackProtocol: undefined, trackViewportProvisioning: undefined, virtualMonitorControl: false, viewportProvisioning: false, initialViewportProtocol: undefined, streamProfileViewportProtocol: undefined, monitors: [] }); await delay(120); assert.equal(f.relay.sessions.has(s.id), true);
  s.host.json({ type: 'stream.lock', sessionId: s.id, state: 'ready' }); await s.viewer.take(type('stream.lock'), 'ready'); await delay(60); assert.equal(f.relay.sessions.has(s.id), true); await s.host.tell(twoOutputs);
  s.tunnel.send(packet({ track: '1', pts: 2 })); await s.viewer.take(Buffer.isBuffer, 'a picture after it');
  // Much later the report counts again.
  f.relay.sessions.get(s.id).lock.at -= 60000; await s.host.tell({ ...open, viewportEncoderLimitsProtocol: undefined }); assert.equal((await s.viewer.take(type('stream.unavailable'), 'the end')).reason, 'track_streaming_unavailable');
  s.host.terminate(); await until(() => !f.relay.hosts.has(pc) && !f.relay.sessions.size, 'the Host to be gone');
  const before = await begin(hello({})); await before.host.tell(lockedBefore); assert.equal((await before.viewer.take(type('stream.unavailable'), 'the end')).reason, 'track_streaming_unavailable');
});

test('Two monitors are not asked of a locked PC, nor another count', async t => {
  const f = await fixture(t), host = await f.host();
  assert.deepEqual(refusal(await f.connect({ mode: 'stream', options: trackOptions, mediaProtocol: 'tracks-v1', tracks: requests })).slice(0, 2), [409, 'track_streaming_unavailable']);
  const count = await f.call(`/desktops/${pc}/display`, { method: 'POST', data: { count: 2 } }); assert.deepEqual([count.status, count.body.error?.code], [409, 'display_control_unavailable']);
  assert.deepEqual(host.all('host.display.configure'), [], 'nothing was asked of the Host'); assert.equal((await f.listed()).canConnect, true, 'and the desktop is free');
});

test('The Host\'s word of the lock: its own session, its three fields, a state this broker knows, once', async t => {
  const f = await fixture(t), host = await f.host(), s = await f.streaming(host);
  s.lock('locked'); await s.viewer.take(type('stream.lock'), 'the lock');
  s.lock('locked'); s.lock('dreaming'); host.json({ type: 'stream.lock', sessionId: randomUUID(), state: 'unlocked' }); host.json({ type: 'pong', id: 'after' }); await s.viewer.take(type('pong'), 'what comes after');
  assert.equal(s.viewer.all('stream.lock').length, 1); assert.equal(f.relay.hosts.has(pc), true); assert.equal(f.relay.sessions.get(s.id).lock.state, 'locked');
  host.json({ type: 'stream.lock', sessionId: s.id, state: 'unlocked', why: 'because' }); await until(() => !f.relay.hosts.has(pc), 'a Host that breaks the protocol to be cut');
});

test('A client that was away hears how Windows stands now', async t => {
  const f = await fixture(t), host = await f.host(), s = await f.streaming(host), { token } = await s.viewer.take(type('session.resume.token'), 'the token');
  s.lock('locked'); await s.viewer.take(type('stream.lock'), 'the lock'); s.viewer.terminate(); await until(() => f.relay.sessions.get(s.id)?.detached, 'the client to be away');
  s.lock('unlocked'); s.lock('ready'); await until(() => f.relay.sessions.get(s.id).lock.state === 'ready', 'the unlock');
  const back = await f.client(s.id, { 'X-Multitap-Resume': token }); await back.take(type('session.resumed'), 'the resume'); assert.deepEqual(await back.take(type('stream.lock'), 'the state'), { type: 'stream.lock', sessionId: s.id, state: 'ready' });
});

test('Only the account the PC is assigned to', async t => {
  const f = await fixture(t); await f.host(); assert.deepEqual(refusal(await f.connect(asking, pc, 'bobby')).slice(0, 2), [404, 'desktop_not_found']);
});
