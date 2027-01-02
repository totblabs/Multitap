// The real broker code with a made-up desktop (and one that is off) and a stand-in Host that streams a test picture in the size the
// app asks for, for the Android app on an emulator (run.mjs). Memory database and a throwaway account.
//   node host.mjs <folder for the clips> <public origin> [port] [control port] [UDP port]
// SERVER_CLOCK_BEHIND=<hours> with node --import clock.mjs: this server's clock is behind the machine's.
// The control port (loopback only) answers GET /state, /events and POST /do/<cut|refuse|accept|udpoff|udpon|hold|move|restart|second|secondaway>
// (second: the desktop that is off gets a Host as well, until secondaway; the picture goes where the last session began)
// (hold: a desktop nothing moves on, whose picture comes when it is asked for and once a second; move: the clip again)
// (restart: the server stops as a process that is told to, is away for 3 s, and the next one starts: restart-resume-v1)
// (phonein, pcin: the account's other device signs in as well; otherout: it signs the app out; otheraway: it leaves. other-device.mjs).
// (admin, person: an administrator changes what the account is, as the administrator page does; its sign-ins end with that. With
// PROBE_ROLE=admin it is an administrator from the start: app-monitoring-v1. The Host then also says once a second how its picture runs
// (stream.stats: the pictures and bytes it really sent), and gives its screen as a small picture when the server asks
// (thumbnail-capture-v1; make-picture.sh: the clip's quarters the other way round, so that it is never taken for the stream).)
// With PROBE_DRIVES=yes folders may be shared, and GET /drive/<stat|list>/<path> asks the app about the first of them.
// With PROBE_POINTER=yes the desktop has a mouse of its own (pointer-host.mjs); POST /do/<game|desktop>: a program hides the cursor and takes
// movement, or shows it again at a quarter from the left and three quarters down. POST /do/<pointer|nopointer> gives the desktop that mouse,
// or takes it away again, while this runs: for the connections made from then on.
// With PROBE_SOUND=keeps|ends the desktop sounds all the time (desktop-sound.mjs), and a new size takes the time it took on a real Windows;
// over it the sound goes on as from a Host with sound-over-size-v1, or ends as from one before it. PROBE_OPUS: where the package opusscript is.
// POST /do/<soundkeeps|soundends>: the other of the two, for the sizes asked for from then on. POST /do/hole: 19 to 25 ms of the sound are lost at the capture. GET /state says the time here (now).
import { createHash, randomUUID, randomBytes } from 'node:crypto';
import { crc32, deflateSync } from 'node:zlib';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import { once } from 'node:events';
import { execFile } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { Vault } from '../../server/src/vault.mjs';
import { Store } from '../../server/src/store.mjs';
import { buildServer, VERSION } from '../../server/src/http.mjs';
import { newToken, tokenHash, hashPassword } from '../../server/src/security.mjs';
import { setTimeout as delay } from 'node:timers/promises';
import { accessUnits } from './clip.mjs';
import { UdpHost } from './udp-host.mjs';
import { ClipboardHost } from './clipboard-host.mjs';
import { DriveHost } from './drive-host.mjs';
import { PointerHost, pointerCapabilities } from './pointer-host.mjs';
import { DesktopSound, real } from './desktop-sound.mjs';
import { OtherDevice } from './other-device.mjs';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');

const [folder, publicOrigin, port = '8080', controlPort = '8081', udpPort = '8082'] = process.argv.slice(2);
const say = (...a) => console.log(new Date().toISOString().slice(11, 23), ...a);
setTimeout(() => { say('time is up'); process.exit(3); }, Number(process.env.PROBE_MINUTES ?? 40) * 60_000).unref();

// The picture in one size, made when it is first asked for.
const FPS = 30, clips = new Map();
function clipOf(width, height) {
  const key = `${width}x${height}`, path = join(folder, `clip-${key}.h264`);
  if (!clips.has(key)) clips.set(key, new Promise((done, fail) => execFile(process.env.MAKE_CLIP ?? 'bash', [fileURLToPath(new URL('make-clip.sh', import.meta.url)), path, String(width), String(height)], error => {
    if (error) return fail(error);
    const units = accessUnits(readFileSync(path)); units[0]?.key ? done(units) : fail(Error('the clip must start with a key frame'));
  })));
  return clips.get(key);
}
const state = { version: VERSION, frames: 0, keyRequests: 0, starts: 0, stops: 0, resets: 0, desktop: 0, inputs: {}, taps: [], wheel: { x: 0, y: 0 }, text: [], lastInputAt: null, streaming: false, source: null, encoded: null, resizes: [], sessions: 0, cuts: 0, path: 'websocket', udp: null, restarts: [], drops: [], sounds: 0 };

const store = new Store(':memory:'), machineUuid = randomUUID();
const secondUuid = randomUUID();
store.syncProxmox([{ node: 'synthetic', vmid: 60000, name: 'Probe desktop', status: 'running', machineUuid },
  { node: 'synthetic', vmid: 60001, name: 'Second desktop', status: 'stopped', machineUuid: secondUuid }], 'synthetic');
const login = { username: 'probe', password: 'Probe-desk-1280' };
// The administrator who stays one whatever the account becomes (the last administrator cannot be made a person).
const keeper = store.addUser({ name: 'keeper', passwordHash: await hashPassword(randomUUID()), role: 'admin' });
store.addUser({ name: login.username, passwordHash: await hashPassword(login.password), role: process.env.PROBE_ROLE === 'admin' ? 'admin' : 'user' });
store.assign('probe', 'pve-60000'); store.assign('probe', 'pve-60001');
// Files may go to the desktop and come from it; no text, so neither clipboard is looked at.
const drives = process.env.PROBE_DRIVES === 'yes';
store.updateAssignmentPolicy('probe', 'pve-60000', { clipboardPolicy: { textToRemote: false, textToLocal: false, filesToRemote: true, filesToLocal: true },
  devicePolicy: { drives, printers: false, usbDevices: false, smartCards: false, serialPorts: false } }, 'synthetic');
const hostToken = newToken(), enrollment = tokenHash(newToken());
store.issueEnrollment('pve-60000', machineUuid, enrollment, 'synthetic');
store.consumeEnrollment(enrollment, machineUuid, { hostname: 'Probe', version: '1.1.86', tokenHash: tokenHash(hostToken) });
// The list names only desktops whose Host was registered once.
const secondEnrollment = tokenHash(newToken()), secondToken = newToken();
store.issueEnrollment('pve-60001', secondUuid, secondEnrollment, 'synthetic');
store.consumeEnrollment(secondEnrollment, secondUuid, { hostname: 'Second', version: '1.1.86', tokenHash: tokenHash(secondToken) });
const vault = new Vault(randomBytes(32)); let server, refuse = false;
async function start(carried = null) {
server = await buildServer({ store, vault, proxmox: Object.freeze({}),
  publicOrigin, allowInsecureHttp: true, relayOptions: { carried, udp: { host: '127.0.0.1', port: Number(udpPort), media: true, logger: console,
    relays: { host: [{ host: '127.0.0.1', port: Number(udpPort) }], client: [{ host: new URL(publicOrigin).hostname, port: Number(udpPort) }] } } }, logger: { error: (...a) => say('broker error', ...a) } });
server.prependListener('request', (q, r) => {
  const at = performance.now(), path = q.url.split('?')[0]; let read = 0; say('http', q.method, path); q.once('end', () => { read = performance.now() - at; });
  // A sign-in always says how it was answered; anything else only when it was slow or had no answer.
  r.once('close', () => { const ms = performance.now() - at; if (path.includes('/auth/login') || ms > 1000 || !r.writableFinished) say('http', q.method, path, r.writableFinished ? r.statusCode : 'NO ANSWER', `${ms | 0} ms, read after ${read | 0} ms`); });
});
server.prependListener('upgrade', (q, socket) => { say('upgrade', q.url.split('?')[0]); if (refuse && q.url.includes('/sessions/')) socket.destroy(); });
server.listen(Number(port), '127.0.0.1'); await once(server, 'listening');
}
await start();
// This process stood still: its answers were late for that reason.
let beat = performance.now(); setInterval(() => { const now = performance.now(); if (now - beat > 700) say('THIS PROCESS STOOD STILL', `${now - beat - 200 | 0} ms`); beat = now; }, 200).unref();
say('broker', VERSION, 'ready on', publicOrigin);

// One virtual screen that takes any size, as the Host's does.
const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true,
  dynamicResolution: true, viewportProvisioning: true, resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', viewportEncoderLimitsProtocol: 'separate-v1',
  streamSizeProtocol: 'stream-size-v2', resizeAcceptProtocol: 'resize-accept-v1',
  // Without this word the app sends no turn across: two fingers that went to the right came as nothing (53276696212).
  horizontalWheelProtocol: 'horizontal-wheel-v1',
  keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1', udpMediaProtocol: 'udp-media-v1', bitrateProtocol: 'bitrate-adaptive-v1', maxBitrate: 100000000, clipboard: true, clipboardSync: true, hostChannelResumeProtocol: 'channel-resume-v1', ...(drives ? { driveProtocol: 'drive-v1', driveFs: true } : {}), ...(process.env.PROBE_POINTER === 'yes' ? pointerCapabilities : {}),
  // The desktop takes a pen as a pen (pen-input-v1); PROBE_PEN=no is a Host that cannot, where the app's pen is a mouse.
  ...(process.env.PROBE_PEN === 'no' ? {} : { penInputProtocol: 'pen-input-v1' }),
  monitors: [{ id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }] }] };
const desktop = process.env.PROBE_SOUND ? new DesktopSound(process.env.PROBE_SOUND === 'keeps', (of, pts, packet) => {
  const b = Buffer.alloc(12 + packet.length); b[0] = 2; b.writeUInt16LE(of, 2); b.writeBigUInt64LE(pts, 4); packet.copy(b, 12);
  if (state.path === 'udp') udp?.media(b); else if (desk.host.readyState === 1) desk.host.send(b);
}) : null;
if (desktop) { capabilities.audioCodecProtocol = 'audio-opus-v1'; state.sizes = []; state.holes = []; }
// The runs that look at the monitoring: the Host's own word of its picture, and its screen as a small picture.
const watched = process.env.PROBE_ROLE === 'admin', smallSize = [320, 180];
if (watched) Object.assign(capabilities, { thumbnailCaptureProtocol: 'thumbnail-capture-v1', thumbnailPrivacy: { protocol: 'thumbnail-privacy-v1', epoch: randomBytes(8).toString('hex') + '0000000000000001', allowed: true } });
let small = null;
const smallPicture = () => small ??= new Promise((done, fail) => { const path = join(folder, 'small.jpg');
  execFile(process.env.MAKE_CLIP ?? 'bash', [fileURLToPath(new URL('make-picture.sh', import.meta.url)), path, ...smallSize.map(String)], error => error ? fail(error) : done(readFileSync(path))); });
// Host to server: "TVP1", the request, the JPEG; then what it is.
async function thumbnail(to, requestId) {
  let jpeg; try { jpeg = await smallPicture(); } catch (e) { say('no small picture', e.message); tell(to, { type: 'host.thumbnail.result', requestId, state: 'failed' }); return; }
  if (to.host?.readyState !== 1) return;
  to.host.send(Buffer.concat([Buffer.from('TVP1' + requestId, 'latin1'), jpeg])); state.thumbnails = (state.thumbnails ?? 0) + 1;
  tell(to, { type: 'host.thumbnail.result', requestId, state: 'captured', epoch: capabilities.thumbnailPrivacy.epoch, bytes: jpeg.length, width: smallSize[0], height: smallSize[1] });
}
const desks = [{ token: hostToken, uuid: machineUuid, on: true }, { token: secondToken, uuid: secondUuid, on: false }];
let desk = desks[0]; // the one whose picture is (or was last) asked for
const tell = (to, m) => { if (to.host?.readyState === 1) to.host.send(JSON.stringify(m)); }, send = m => tell(desk, m);
// host-resume-v1: after a restart of the server it comes back by itself and offers the stream it kept.
function dial(mine) {
  const host = mine.host = new WebSocket(`ws://127.0.0.1:${port}/api/v1/hosts/channel`, { perMessageDeflate: false, headers: {
    Authorization: 'Host ' + mine.token, 'X-Multitap-Host-Protocol': 'capabilities-v1', 'X-Multitap-Host-Machine': mine.uuid } });
  let opened = false;
  host.on('open', () => { opened = true; mine.restarting = false; tell(mine, { type: 'host.capabilities', capabilities }); if (state.streaming && mine === desk) send({ type: 'host.session.resume', sessions: [sessionId] }); });
  host.on('error', e => say('host error', e.message));
  host.on('close', c => { say('host closed', desks.indexOf(mine), c); if (!mine.on) return; if (!mine.restarting) process.exit(4); setTimeout(dial, opened ? 0 : 250, mine); });
  host.on('message', (d, binary) => received(mine, d, binary));
}
setInterval(() => { for (const one of desks) tell(one, { type: 'host.heartbeat', capabilities }); }, 10_000);

let clip = null, epoch = 0, lead = 0, turn = 0, box = null, timer = null, at = 0, sent = 0, opening = true, wantKey = true, began = 0, udp = null, udpReady = false, udpOff = false, sessionId = '', clipboard = null, drive = null, pointer = null, held = false, more = 0, sentAt = 0, sentBytes = 0;
function picture() {
  // A decoder may show a picture only when a few more have come. A picture that stands still is sent again every second, as the Host
  // does: the app ends a stream it has heard nothing of for 15 s.
  if (held) { if (wantKey) more = Math.max(more, 15); if (!more && performance.now() - sentAt >= 1000) more = 1; if (!more) { began = performance.now() - sent * 1000 / FPS; return; } }
  const due = Math.floor((performance.now() - began) * FPS / 1000);
  while (sent <= due) {
    // The path changes with a key frame, as the Host's does; the first picture of a size is the WebSocket's.
    if (wantKey) { while (!clip[at].key) at = (at + 1) % clip.length; wantKey = opening && udpReady; state.path = udpReady && !udpOff && !opening ? 'udp' : 'websocket'; opening = false; }
    const { data, key } = clip[at], b = Buffer.alloc(12 + data.length);
    b[0] = 1; b[1] = key ? 1 : 0; b.writeUInt16LE(epoch, 2); b.writeBigUInt64LE(BigInt(Math.round(lead * 1000 + sent * 1e6 / FPS)), 4); data.copy(b, 12);
    if (state.path === 'udp') udp.media(b); else if (desk.host.readyState === 1) desk.host.send(b);
    if (key && state.path !== 'udp') pointer?.picture(epoch);
    if (key) desktop?.shown();
    at = (at + 1) % clip.length; sent++; sentAt = performance.now(); state.frames++; sentBytes += b.length; if (more) more--;
  }
}
// What the Host says of its picture once a second, as the real one does: here what was really sent in that second.
if (watched) { let frames = 0, bytes = 0, from = performance.now(); setInterval(() => {
  const now = performance.now(), seconds = (now - from) / 1000, fps = Math.max(0, state.frames - frames) / seconds, kbps = Math.max(0, sentBytes - bytes) * 8 / 1000 / seconds;
  frames = state.frames; bytes = sentBytes; from = now;
  if (state.streaming && timer) { send({ type: 'stream.stats', sessionId, epoch, capturedFps: Math.round(fps * 10) / 10, encodedFps: Math.round(fps * 10) / 10, bitrateKbps: Math.round(kbps) }); state.said = { fps: Math.round(fps * 10) / 10, kbps: Math.round(kbps) }; (state.saidAll ??= []).push(state.said); if (state.saidAll.length > 30) state.saidAll.shift(); }
}, 1000); }
// What is asked for (a start's first size, or a later one) as a picture within the app's limits; then its frames.
async function show(wanted, limits) {
  const mine = ++turn, from = performance.now(), size = desktop && wanted.resizeId ? { at: Date.now(), plan: real[state.sizes.length % real.length] } : null; clearInterval(timer); timer = null;
  if (size) { state.sizes.push(size); desktop.asked(); }
  const { width: w, height: h } = wanted, scale = Math.min(1, limits.maxWidth / w, limits.maxHeight / h, Math.sqrt((limits.maxPixels ?? Infinity) / (w * h)));
  const width = Math.floor(w * scale / 2) * 2, height = Math.floor(h * scale / 2) * 2, units = await clipOf(width, height);
  if (size) await delay(Math.max(0, size.plan[0] - (performance.now() - from)));
  if (mine !== turn) return;
  const { requestId, resizeId } = wanted; clip = units; epoch = wanted.epoch ?? 0; at = 0; sent = 0; began = performance.now(); opening = wantKey = true;
  lead = 0; if (desktop) { lead = size ? size.plan[1] - size.plan[0] : 20; began += lead; desktop.begins(epoch, began - lead); }
  state.source = [w, h]; state.encoded = [width, height]; capabilities.monitors[0] = { id: '0', width: w, height: h, primary: true, modes: [{ width: w, height: h, refreshRate: 60 }] };
  state.resizes = [...state.resizes.slice(-19), { w, h, width, height, ms: Math.round(performance.now() - from) }];
  send({ type: 'stream.info', sessionId, ...(resizeId ? { requestId, resizeId, epoch } : {}), codec: 'h264', width, height, sourceWidth: w, sourceHeight: h, fpsTarget: wanted.fps ?? FPS,
    audio: { sampleRate: 48000, channels: 2, format: desktop ? 'opus' : 's16le', available: true } });
  if (size) { size.infoMs = Math.round(performance.now() - from); size.width = width; }
  timer = setInterval(picture, desktop ? 2 : 10);
}
// The desktop's sound: a tone, or (level 0) the silent packets of a program that holds its sound device open and plays nothing.
let sounding = null;
function sound(ms, level) {
  clearInterval(sounding); const from = Math.ceil(performance.now() / 10), last = from + ms / 10; let n = from;
  sounding = setInterval(() => {
    for (const due = performance.now() / 10; n <= due && n < last; n++) {
      const b = Buffer.alloc(12 + 480 * 4); b[0] = 2; b.writeUInt16LE(epoch, 2); b.writeBigUInt64LE(BigInt(n) * 10_000n, 4);
      for (let i = 0; i < 480; i++) { const v = Math.round(level * Math.sin((n * 480 + i) * 2 * Math.PI * 440 / 48000)); b.writeInt16LE(v, 12 + i * 4); b.writeInt16LE(v, 14 + i * 4); }
      if (state.path === 'udp') udp.media(b); else if (desk.host.readyState === 1) desk.host.send(b); state.sounds++;
    }
    if (n >= last) clearInterval(sounding);
  }, 10);
}
function stop() { turn++; desktop?.ends(); clearInterval(timer); clearInterval(sounding); timer = null; clipboard?.close(); clipboard = null; drive?.close(); drive = null; pointer = null; udp?.close(); udp = null; udpReady = false; state.streaming = false; state.path = 'websocket'; }
function received(from, d, binary) {
  if (binary) return;
  const m = JSON.parse(d.toString());
  if (/\.ack$/.test(m.type)) return;
  if (m.type === 'host.thumbnail.request') { say('HOST', desks.indexOf(from), 'GOT', m.type); if (watched) thumbnail(from, m.requestId); return; }
  // What the desktop that was left still hears is about its own stream, which is over.
  if (from !== desk && m.type !== 'session.start') { if (m.type === 'session.stop') state.stops++; say('HOST', desks.indexOf(from), 'GOT', m.type, 'after its stream'); return; }
  if (pointer?.received(m)) return;
  if (m.type === 'input') {
    const e = m.event ?? 'none'; state.inputs[e] = (state.inputs[e] ?? 0) + 1; state.lastInputAt = Date.now();
    // The last 20 of each kind: a drag's moves must not push its press out.
    // (Of a pen the last 200: one step's whole stroke.)
    if (e === 'button' || e === 'move' || e === 'pen') { const same = state.taps.filter(t => t.event === e); state.taps = [...state.taps.filter(t => same.length < (e === 'pen' ? 200 : 20) || t !== same[0]), { ...m, type: undefined, at: Date.now() }]; }
    if (e === 'wheel') state.wheel[m.horizontal ? 'x' : 'y'] += m.delta;
    if (e === 'text' || e === 'key') state.text = [...state.text.slice(-99), { ...m, type: undefined }];
    return;
  }
  // The app ends a stream whose Host answers nothing for 15 seconds.
  if (m.type === 'ping') { send({ type: 'pong', id: m.id }); return; }
  if (m.type === 'stream.decoder' || m.type === 'stream.feedback') return;
  say('HOST GOT', m.type, ...(m.type === 'session.start' || m.type === 'stream.resize' ? [JSON.stringify({ ...m, sessionId: undefined })] : []));
  if (m.type === 'session.start') {
    stop(); desk = from; state.desktop = desks.indexOf(from); state.starts++; state.streaming = true; sessionId = m.sessionId; state.pen = m.penInputProtocol === 'pen-input-v1';
    const own = m.decoderLimits ?? {}; box = { ...own, maxWidth: Math.min(m.width, own.maxWidth ?? Infinity), maxHeight: Math.min(m.height, own.maxHeight ?? Infinity) };
    if (m.clipboardUrl) clipboard = new ClipboardHost(`ws://127.0.0.1:${port}${new URL(m.clipboardUrl).pathname}`, desk.token, say, state.drops, () => copied);
    if (m.cursorProtocol) { state.pointer = { negotiated: m.pointerHoldProtocol === 'pointer-hold-v1' }; pointer = new PointerHost(sessionId, send, b => { if (desk.host.readyState === 1) desk.host.send(b); }, state.pointer); }
    if (m.driveUrl) drive = new DriveHost(`ws://127.0.0.1:${port}${new URL(m.driveUrl).pathname}`, desk.token, say);
    void show(m.initialViewport ?? { width: 1280, height: 720, fps: m.fps }, box);
  } else if (m.type === 'stream.resize') {
    if (m.resizeAcceptProtocol) send({ type: 'stream.resize.accepted', sessionId, requestId: m.requestId, resizeId: m.resizeId, epoch: m.epoch });
    void show(m, m.decoderLimits ?? box);
  } else if (m.type === 'stream.keyframe') { state.keyRequests++; wantKey = true; }
  else if (m.type === 'session.stop') { state.stops++; stop(); }
  else if (m.type === 'udp.grant') {
    udp?.close(); udpReady = false;
    udp = new UdpHost(sessionId, send, { key: () => { state.keyRequests++; wantKey = true; }, ready: () => { udpReady = true; wantKey = true; say('UDP media may go'); } });
    state.udp = udp.stats; udp.grant(m);
  } else if (m.type === 'udp.key') udp?.key(m);
  else if (m.type === 'input.reset') state.resets++;
}
dial(desks[0]);

function events() {
  const rows = store.db.prepare('SELECT report FROM records.client_diagnostics ORDER BY received_at').all();
  return rows.flatMap(r => { try { const j = JSON.parse(r.report); return (j.events ?? []).map(e => ({ platform: j.platform, ...e })); } catch { return []; } });
}
// What was copied on the desktop (phone-save-v1): a folder with a large and an empty file and one beside it, or one picture.
let copied = [];
function copy(files) { copied = files; state.copied = files.map(({ path, bytes }) => ({ path, size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex') })); }
// A PNG of one colour, 64 x 64.
function png() {
  const part = (kind, data) => { const body = Buffer.concat([Buffer.from(kind), data]), size = Buffer.alloc(4), sum = Buffer.alloc(4); size.writeUInt32BE(data.length); sum.writeUInt32BE(crc32(body)); return Buffer.concat([size, body, sum]); };
  const head = Buffer.alloc(13); head.writeUInt32BE(64, 0); head.writeUInt32BE(64, 4); head[8] = 8; head[9] = 2;
  const line = Buffer.concat([Buffer.from([0]), Buffer.alloc(64 * 3, 160)]);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), part('IHDR', head), part('IDAT', deflateSync(Buffer.concat(Array(64).fill(line)))), part('IEND', Buffer.alloc(0))]);
}
const other = new OtherDevice(`http://127.0.0.1:${port}`, publicOrigin, login, say);
// What the administrator page's own request does (admin-http.mjs, PUT /api/v1/admin/users/<name>), without the page.
function become(role) {
  const { id } = store.findUser(login.username); store.updateUser(login.username, { role }, keeper, id);
  server.relay.clipboardPolicyChanged(id); server.relay.devicePolicyChanged(id); server.relay.revalidate();
}
const acts = {
  admin: () => become('admin'), person: () => become('user'),
  phonein: () => other.signIn('android'), pcin: () => other.signIn('windows'), otherout: () => other.signOthersOut(), otheraway: () => other.leave(),
  copyfolder() { copy([{ path: 'Reports/desk-1.bin', bytes: randomBytes(8 << 20) }, { path: 'Reports/2026/empty.txt', bytes: Buffer.alloc(0) }, { path: 'desk-2.txt', bytes: Buffer.from('from the desktop') }]); },
  copypicture() { copy([{ path: 'desk-3.png', bytes: png() }]); },
  copyimage() { copy([{ path: '', bytes: png(), image: { width: 64, height: 64 } }]); },
  copymany() { copy([{ path: 'many.txt', bytes: Buffer.from('one more of the same name') }]); },
  copynothing() { copy([]); },
  cut() { for (const s of server.relay.sessions.values()) if (s.ws) { state.cuts++; s.ws.terminate(); } },
  refuse() { refuse = true; }, accept() { refuse = false; },
  udpoff() { udpOff = true; wantKey = true; }, udpon() { udpOff = false; wantKey = true; },
  hold() { held = true; }, move() { held = false; },
  game() { pointer?.takes('movement'); }, desktop() { pointer?.takes('places', 0.25, 0.75); },
  // What the Host can do goes with every heartbeat; the server takes the one that comes now as it takes the next.
  pointer() { Object.assign(capabilities, pointerCapabilities); for (const one of desks) tell(one, { type: 'host.heartbeat', capabilities }); },
  nopointer() { for (const name of Object.keys(pointerCapabilities)) delete capabilities[name]; for (const one of desks) tell(one, { type: 'host.heartbeat', capabilities }); },
  soundkeeps() { if (desktop) desktop.keeps = true; }, soundends() { if (desktop) desktop.keeps = false; },
  hole() { if (!desktop) return; const ms = [19, 21, 23, 25][state.holes.length % 4]; state.holes.push({ at: Date.now(), ms }); desktop.lose(ms); },
  tone() { sound(500, 8000); }, longtone() { sound(7000, 8000); }, silentsound() { sound(10_000, 0); },
  second() { if (!desks[1].on) { desks[1].on = true; dial(desks[1]); } }, secondaway() { desks[1].on = false; desks[1].host?.close(); },
  async restart(away = 3000) {
    const row = { streams: 0, taken: 0 }; state.restarts.push(row); for (const one of desks) one.restarting = true; let kept = null;
    row.streams = server.relay.carry(value => { kept = JSON.parse(JSON.stringify(value)); }); await new Promise(done => server.close(done)); await delay(away); await start(kept); row.taken = server.relay.carriedSessions;
  },
};
createServer((q, res) => {
  const act = q.method === 'POST' && q.url.match(/^\/do\/([a-z]+)$/)?.[1];
  // The answer comes when the act is done: the test reads the state right after it. Only a server that is away is the test's own to wait for.
  if (act && Object.hasOwn(acts, act)) {
    say('do', act); const done = Promise.resolve(acts[act]()).catch(error => { say('do', act, 'FAILED', error.stack); process.exit(5); });
    if (act === 'restart') res.end('ok'); else done.then(() => res.end('ok')); return;
  }
  const question = q.url.match(/^\/drive\/(stat|list)\/(.*)$/);
  if (question) { (drive?.ask(question[1], decodeURIComponent(question[2])) ?? Promise.resolve({ ok: false, error: 'no desktop is open' })).then(answer => res.end(JSON.stringify(answer))); return; }
  if (q.url === '/state') { state.now = Date.now(); state.other = other.told; state.shares = drive?.shares ?? []; state.sessions = server.relay.sessions.size; state.attached = [...server.relay.sessions.values()].filter(s => s.ws).length; res.end(JSON.stringify(state)); return; }
  if (q.url === '/events') { res.end(JSON.stringify(events())); return; }
  res.statusCode = 404; res.end();
// The test looks at the screen for seconds between two questions: the connection stays open meanwhile.
}).listen(Number(controlPort), '127.0.0.1').keepAliveTimeout = 600_000;
