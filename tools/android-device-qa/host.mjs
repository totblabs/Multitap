// The real broker code with one made-up desktop and a stand-in Host that streams a small test clip,
// for the Android app on an emulator (run.mjs). Memory database and a throwaway account.
//   node host.mjs <clip.h264> <public origin> [port] [control port] [UDP port]
// The control port (loopback only) answers GET /state, /events and POST /do/<cut|refuse|accept|udpoff|udpon>.
import { randomUUID, randomBytes } from 'node:crypto';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import { once } from 'node:events';
import { readFileSync } from 'node:fs';
import { Vault } from '../../server/src/vault.mjs';
import { Store } from '../../server/src/store.mjs';
import { buildServer, VERSION } from '../../server/src/http.mjs';
import { newToken, tokenHash, hashPassword } from '../../server/src/security.mjs';
import { accessUnits } from './clip.mjs';
import { UdpHost } from './udp-host.mjs';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');

const [clipPath, publicOrigin, port = '8080', controlPort = '8081', udpPort = '8082'] = process.argv.slice(2);
const say = (...a) => console.log(new Date().toISOString().slice(11, 23), ...a);
setTimeout(() => { say('time is up'); process.exit(3); }, 40 * 60_000).unref();

const clip = accessUnits(readFileSync(clipPath)), FPS = 30;
if (!clip.length || !clip[0].key) throw Error('the clip must start with a key frame');
const state = { version: VERSION, frames: 0, keyRequests: 0, starts: 0, stops: 0, resets: 0, inputs: {}, taps: [], text: [], lastInputAt: null, streaming: false, sessions: 0, cuts: 0, path: 'websocket', udp: null };

const store = new Store(':memory:'), machineUuid = randomUUID();
store.syncProxmox([{ node: 'synthetic', vmid: 60000, name: 'Probe desktop', status: 'running', machineUuid }], 'synthetic');
store.addUser({ name: 'probe', passwordHash: await hashPassword('Probe-desk-1280') });
store.assign('probe', 'pve-60000');
const hostToken = newToken(), enrollment = tokenHash(newToken());
store.issueEnrollment('pve-60000', machineUuid, enrollment, 'synthetic');
store.consumeEnrollment(enrollment, machineUuid, { hostname: 'Probe', version: '1.1.86', tokenHash: tokenHash(hostToken) });
const server = await buildServer({ store, vault: new Vault(randomBytes(32)), proxmox: Object.freeze({}),
  publicOrigin, allowInsecureHttp: true, relayOptions: { udp: { host: '0.0.0.0', port: Number(udpPort), media: true, logger: console,
    relays: { host: [{ host: '127.0.0.1', port: Number(udpPort) }], client: [{ host: new URL(publicOrigin).hostname, port: Number(udpPort) }] } } }, logger: { error: (...a) => say('broker error', ...a) } });
server.prependListener('request', q => say('http', q.method, q.url.split('?')[0]));
let refuse = false;
server.prependListener('upgrade', (q, socket) => { say('upgrade', q.url.split('?')[0]); if (refuse && q.url.includes('/sessions/')) socket.destroy(); });
server.listen(Number(port), '0.0.0.0'); await once(server, 'listening');
say('broker', VERSION, 'ready on', publicOrigin);

const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true,
  keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1', udpMediaProtocol: 'udp-media-v1' };
const host = new WebSocket(`ws://127.0.0.1:${port}/api/v1/hosts/channel`, { perMessageDeflate: false, headers: {
  Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1', 'X-Multitap-Host-Machine': machineUuid } });
const send = m => host.send(JSON.stringify(m));
host.on('open', () => send({ type: 'host.capabilities', capabilities }));
host.on('error', e => say('host error', e.message));
host.on('close', c => { say('host closed', c); process.exit(4); });
setInterval(() => send({ type: 'host.heartbeat', capabilities }), 10_000);

let timer = null, at = 0, sent = 0, wantKey = true, began = 0, udp = null, udpReady = false, udpOff = false, sessionId = '';
function picture() {
  const due = Math.floor((performance.now() - began) * FPS / 1000);
  while (sent <= due) {
    // The path changes with a key frame, as the Host's does.
    if (wantKey) { while (!clip[at].key) at = (at + 1) % clip.length; wantKey = false; state.path = udpReady && !udpOff ? 'udp' : 'websocket'; }
    const { data, key } = clip[at], b = Buffer.alloc(12 + data.length);
    b[0] = 1; b[1] = key ? 1 : 0; b.writeBigUInt64LE(BigInt(Math.round(sent * 1e6 / FPS)), 4); data.copy(b, 12);
    if (state.path === 'udp') udp.media(b); else host.send(b);
    at = (at + 1) % clip.length; sent++; state.frames++;
  }
}
function stop() { clearInterval(timer); timer = null; udp?.close(); udp = null; udpReady = false; state.streaming = false; state.path = 'websocket'; }
host.on('message', (d, binary) => {
  if (binary) return;
  const m = JSON.parse(d.toString());
  if (/\.ack$/.test(m.type)) return;
  if (m.type === 'input') {
    const e = m.event ?? 'none'; state.inputs[e] = (state.inputs[e] ?? 0) + 1; state.lastInputAt = Date.now();
    if (e === 'button' || e === 'move') state.taps = [...state.taps.slice(-19), { ...m, type: undefined }];
    if (e === 'text' || e === 'key') state.text = [...state.text.slice(-19), { ...m, type: undefined }];
    return;
  }
  say('HOST GOT', m.type);
  if (m.type === 'session.start') {
    stop(); state.starts++; state.streaming = true; sessionId = m.sessionId;
    send({ type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1280, sourceHeight: 720, fpsTarget: FPS,
      audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } });
    began = performance.now(); sent = 0; wantKey = true; timer = setInterval(picture, 10);
  } else if (m.type === 'stream.keyframe') { state.keyRequests++; wantKey = true; }
  else if (m.type === 'session.stop') { state.stops++; stop(); }
  else if (m.type === 'udp.grant') {
    udp?.close(); udpReady = false;
    udp = new UdpHost(sessionId, send, { key: () => { state.keyRequests++; wantKey = true; }, ready: () => { udpReady = true; wantKey = true; say('UDP media may go'); } });
    state.udp = udp.stats; udp.grant(m);
  } else if (m.type === 'udp.key') udp?.key(m);
  else if (m.type === 'input.reset') state.resets++;
});

function events() {
  const rows = store.db.prepare('SELECT report FROM client_diagnostics ORDER BY received_at').all();
  return rows.flatMap(r => { try { const j = JSON.parse(r.report); return (j.events ?? []).map(e => ({ platform: j.platform, ...e })); } catch { return []; } });
}
const acts = {
  cut() { for (const s of server.relay.sessions.values()) if (s.ws) { state.cuts++; s.ws.terminate(); } },
  refuse() { refuse = true; }, accept() { refuse = false; },
  udpoff() { udpOff = true; wantKey = true; }, udpon() { udpOff = false; wantKey = true; },
};
createServer((q, res) => {
  const act = q.method === 'POST' && q.url.match(/^\/do\/([a-z]+)$/)?.[1];
  if (act && Object.hasOwn(acts, act)) { say('do', act); acts[act](); res.end('ok'); return; }
  if (q.url === '/state') { state.sessions = server.relay.sessions.size; state.attached = [...server.relay.sessions.values()].filter(s => s.ws).length; res.end(JSON.stringify(state)); return; }
  if (q.url === '/events') { res.end(JSON.stringify(events())); return; }
  res.statusCode = 404; res.end();
}).listen(Number(controlPort), '127.0.0.1');
