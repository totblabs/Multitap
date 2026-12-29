// The real broker code on 127.0.0.1:80 with one made-up desktop and a stand-in Host,
// so the Windows app can sign in and connect on an address without a port.
// Memory database, loopback only, a throwaway account.
import { randomUUID, randomBytes } from 'node:crypto';
import { createRequire } from 'node:module';
import { once } from 'node:events';
import { Vault } from '../../server/src/vault.mjs';
import { Store } from '../../server/src/store.mjs';
import { buildServer, VERSION } from '../../server/src/http.mjs';
import { newToken, tokenHash, hashPassword } from '../../server/src/security.mjs';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const at = () => new Date().toISOString().slice(11, 23);
const say = (...a) => console.log(at(), ...a);
setTimeout(() => process.exit(0), 45 * 60_000).unref();

const store = new Store(':memory:'), machineUuid = randomUUID();
store.syncProxmox([{ node: 'synthetic', vmid: 60000, name: 'Probe desktop', status: 'running', machineUuid }], 'synthetic');
store.addUser({ name: 'probe', passwordHash: await hashPassword('Probe-desk-1267') });
store.assign('probe', 'pve-60000');
// An administrator, for 모니터링 in the app (app-monitoring-v1).
store.addUser({ name: 'probe-admin', passwordHash: await hashPassword('Probe-admin-1267'), role: 'admin' });
const hostToken = newToken(), enrollment = tokenHash(newToken());
store.issueEnrollment('pve-60000', machineUuid, enrollment, 'synthetic');
store.consumeEnrollment(enrollment, machineUuid, { hostname: 'Probe', version: '1.1.80', tokenHash: tokenHash(hostToken) });
const server = await buildServer({ store, vault: new Vault(randomBytes(32)), proxmox: Object.freeze({}),
  publicOrigin: 'http://127.0.0.1', allowInsecureHttp: true, logger: { error: (...a) => say('broker error', ...a) } });
server.prependListener('request', q => say('http', q.method, q.url.split('?')[0]));
server.prependListener('upgrade', q => say('upgrade', q.url.split('?')[0], 'host header', q.headers.host));
server.listen(80, '127.0.0.1'); await once(server, 'listening');
say('broker', VERSION, 'ready on http://127.0.0.1');

const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1' };
const ws = new WebSocket('ws://127.0.0.1/api/v1/hosts/channel', { perMessageDeflate: false, headers: { Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1', 'X-Multitap-Host-Machine': machineUuid } });
const send = m => ws.send(JSON.stringify(m));
ws.on('open', () => send({ type: 'host.capabilities', capabilities }));
ws.on('error', e => say('host error', e.message)); ws.on('close', c => say('host closed', c));
ws.on('message', (d, binary) => { if (binary) return; const m = JSON.parse(d.toString()); if (/ack|^input$/.test(m.type)) return;
  say('HOST GOT', m.type);
  if (m.type === 'session.start') send({ type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1280, sourceHeight: 720, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } }); });
setInterval(() => send({ type: 'host.heartbeat', capabilities }), 10_000);
let before = '';
setInterval(() => { const now = [...server.relay.sessions.values()].map(s => `session attached=${!!s.ws} ready=${s.streamReady === true}`).join(', ') || 'no session'; if (now !== before) say(before = now); }, 50);
