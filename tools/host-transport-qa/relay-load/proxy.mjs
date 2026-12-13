// S3. Compare a direct stream and a proxied stream on the same local broker.
// Only the local proxy reads our temporary config. It cannot select an upstream.
import { randomUUID, randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { readFileSync, writeFileSync, mkdtempSync, mkdirSync } from 'node:fs';
import { createServer, connect } from 'node:net';
import { createRequire } from 'node:module';
import { setTimeout as sleep } from 'node:timers/promises';
import { join } from 'node:path';
import { Vault } from '../../../server/src/vault.mjs';
import { Store } from '../../../server/src/store.mjs';
import { buildServer } from '../../../server/src/http.mjs';
import { newToken, tokenHash } from '../../../server/src/security.mjs';

const { WebSocket } = createRequire(new URL('../../../server/package.json', import.meta.url))('ws');
const destination = join(import.meta.dirname, '../../../.artifacts/quality/proxy-reload');
mkdirSync(destination, { recursive: true });
const dir = mkdtempSync(join(destination, 'run-'));
const cfg = join(dir, 'proxy.json');
const began = performance.now(),
  ms = () => Math.round((performance.now() - began) * 1000) / 1000;
let phase = 'setup';
// Log the local observation time and fixed fields only. Never print payloads,
// connection URLs, host identifiers, secrets or caught assertion contents.
const history = [];
const log = (event, fields = {}) => {
  const at = ms();
  const line = JSON.stringify({ ms: at, phase, event, ...fields });
  history.push(line);
  if (event === 'failed' || event === 'passed') {
    writeFileSync(join(dir, 'events.jsonl'), history.join('\n') + '\n', { flag: 'wx' });
  }
  console.log(line);
  return at;
};
function fail(code) {
  log('failed', { code });
  process.exit(1);
}
function check(ok, code) {
  if (!ok) fail(code);
}
process.on('uncaughtException', (e) => fail('exception_' + e.name));
process.on('unhandledRejection', (e) => fail('rejection_' + e.name));
setTimeout(() => fail('total_timeout'), 45000).unref();
// Three independent synthetic identities. Only the first two stream.
const n = 3;
const store = new Store(':memory:');
const vault = new Vault(randomBytes(32));
const vms = Array.from({ length: n }, (_, i) => ({
  node: 'synthetic',
  vmid: 60000 + i,
  name: 'Synthetic ' + i,
  status: 'running',
  machineUuid: randomUUID()
}));
store.syncProxmox(vms, 'synthetic');
const peers = vms.map(({ vmid, machineUuid }, i) => {
  const user = 'synthetic' + i,
    desktop = 'pve-' + vmid;
  store.addUser({ name: user, passwordHash: tokenHash(newToken()) });
  store.assign(user, desktop);
  const client = newToken(),
    host = newToken(),
    enrollment = tokenHash(newToken());
  if (!store.createSession(store.findUser(user), tokenHash(client), Date.now(), 3_600_000)) throw Error();
  store.issueEnrollment(desktop, machineUuid, enrollment, 'synthetic');
  store.consumeEnrollment(enrollment, machineUuid, {
    hostname: 'Synthetic' + i,
    version: '0.2.0',
    tokenHash: tokenHash(host)
  });
  return { index: i + 1, desktop, machineUuid, client, host };
});
const server = await buildServer({
  store,
  vault,
  proxmox: Object.freeze({}),
  publicOrigin: 'https://fixture.invalid',
  logger: {
    error() {
      fail('broker_error');
    }
  }
});

server.listen(0, '127.0.0.1');
await once(server, 'listening');
const broker = server.address().port;
const routes = new Set(),
  sockets = new Set();
let suspended = false,
  generation = 0,
  closing = false;
const proxy = createServer((front) => {
  if (suspended) {
    front.destroy();
    return;
  }
  const back = connect(broker, '127.0.0.1');
  const entry = { front, back, generation };
  routes.add(entry);
  function discard() {
    if (!routes.delete(entry)) return;
    front.destroy();
    back.destroy();
  }
  for (const s of [front, back]) {
    s.on('error', discard);
    s.on('close', discard);
    s.setNoDelay(true);
  }
  front.pipe(back);
  back.pipe(front);
});
proxy.listen(0, '127.0.0.1');
await once(proxy, 'listening');
const via = proxy.address().port;
// One reload changes only the configured generation. A second variant
// also drops outstanding connections and refuses new ones until reopened.
function reload(block, drop) {
  writeFileSync(cfg, JSON.stringify({ block, drop, revision: generation + 1 }));
  const cfgNow = JSON.parse(readFileSync(cfg));
  suspended = cfgNow.block;
  generation = cfgNow.revision;
  const applied = log('reload', { generation, suspended, drop, connections: routes.size });
  if (cfgNow.drop)
    for (const { front, back } of routes) {
      front.destroy();
      back.destroy();
    }
  return applied;
}
const wait = async (pred, code, limit = 4000) => {
  const begin = performance.now();
  while (!pred()) {
    check(performance.now() - begin < limit, code);
    await sleep(5);
  }
};
const send = (ws, x) => ws.send(JSON.stringify(x));
const capabilities = {
  service: true,
  interactiveSession: true,
  streaming: true,
  virtualDisplayReady: true,
  keyFrameProtocol: 'keyframe-v1',
  hostResumeProtocol: 'host-resume-v1'
};
const info = {
  type: 'stream.info',
  codec: 'h264',
  width: 1280,
  height: 720,
  sourceWidth: 1920,
  sourceHeight: 1080,
  fpsTarget: 60,
  audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false }
};
function watch(p, role, path, headers) {
  const ws = new WebSocket('ws://127.0.0.1:' + p.port + '/api/v1/' + path, {
    headers,
    agent: false,
    perMessageDeflate: false,
    followRedirects: false,
    handshakeTimeout: 3000
  });
  sockets.add(ws);
  const queue = [];
  ws.on('message', (data, binary) => {
    const m = binary ? data : JSON.parse(data);
    if (m.type === 'host.heartbeat.ack') {
      p.acks++;
      return;
    }
    if (m.type === 'session.start') {
      check(++p.starts === 1, 'repeat_start');
    }
    if (m.type === 'session.stop' && !closing) fail('unexpected_stop');
    if (p.index === 1 && binary) {
      check(m[12] === 1 && m.readUInt32LE(16) === ++p.received, 'control_order');
      return;
    }
    queue.push(m);
    check(queue.length < 64, 'queue_limit');
  });
  ws.on('error', () => {
    if (!ws.intent && !closing) fail('socket_error_' + role);
  });
  ws.on('close', (code) => {
    sockets.delete(ws);
    if (!closing) log('closed', { role, peer: p.index, code });
    check(ws.intent || closing, 'unexpected_close_' + role);
  });
  ws.take = async (type) => {
    const match = (m) => (type === 'picture' ? Buffer.isBuffer(m) : m.type === type);
    await wait(() => queue.some(match), 'missing_' + type);
    return queue.splice(queue.findIndex(match), 1)[0];
  };
  return ws;
}
async function host(p) {
  const h = (p.h = watch(p, 'host', 'hosts/channel', {
    Authorization: 'Host ' + p.host,
    'X-Multitap-Host-Protocol': 'capabilities-v1',
    'X-Multitap-Host-Machine': p.machineUuid
  }));
  await once(h, 'open');
  send(h, { type: 'host.capabilities', capabilities });
  check((await h.take('host.capabilities.ack')).accepted, 'capabilities');
}
function picture(p, key = true) {
  const data = Buffer.alloc(64);
  data[0] = 1;
  data[1] = Number(key);
  data[12] = p.index;
  data.writeUInt32LE(++p.sent, 16);
  p.h.send(data);
}
async function attach(p, resume) {
  const c = (p.c = watch(p, 'client', 'sessions/' + p.id, {
    Authorization: 'Bearer ' + p.client,
    ...(resume ? { 'X-Multitap-Resume': p.resume } : {})
  }));
  const m = await c.take(resume ? 'session.resumed' : 'session.resume.token');
  check(m.sessionId === p.id && m.graceMs === 15000 && m.token !== p.resume && m.token.length === 43, 'token');
  p.resume = m.token;
}
async function stream(p) {
  const response = await fetch('http://127.0.0.1:' + p.port + '/api/v1/desktops/' + p.desktop + '/connect', {
    method: 'POST',
    headers: {
      Origin: 'https://fixture.invalid',
      Authorization: 'Bearer ' + p.client,
      'Content-Type': 'application/json',
      Connection: 'close'
    },
    body: JSON.stringify({ mode: 'stream', sessionResumeProtocol: 'session-resume-v1' })
  });
  check(response.status === 200, 'grant_' + response.status);
  p.id = (await response.json()).sessionId;
  await attach(p, false);
  check((await p.h.take('session.start')).sessionId === p.id, 'start_id');
  send(p.h, info);
  await p.c.take('stream.info');
  picture(p);
  if (p.index === 1) await wait(() => p.received === 1, 'control_first');
  else check((await p.c.take('picture'))[12] === p.index, 'first_frame');
  p.initial = server.relay.sessions.get(p.id);
}
const [control, active, idle] = peers;
for (const p of peers) {
  Object.assign(p, { port: p.index === 1 ? broker : via, starts: 0, acks: 0, sent: 0, received: 0 });
  await host(p);
}
await stream(control);
await stream(active);
const pulse = setInterval(() => {
  for (const p of peers)
    if (p.h.readyState === WebSocket.OPEN) send(p.h, { type: 'host.heartbeat', capabilities });
}, 500);
const source = setInterval(() => picture(control, false), 50);
function unchanged() {
  check(
    control.initial === server.relay.sessions.get(control.id) &&
      control.starts === 1 &&
      idle.starts === 0 &&
      active.starts === 1,
    'session_conflict'
  );
}
async function cut() {
  await wait(() => routes.size === 3, 'route_count');
  for (const s of [active.c, active.h, idle.h]) s.intent = true;
  const begin = reload(true, true);

  await wait(() => routes.size === 0 && sockets.size === 2, 'drain');
  log('drained', { msSinceDrop: +(ms() - begin).toFixed(3), controlReceived: control.received });
  return begin;
}
phase = 'graceful';
await wait(() => routes.size === 3 && idle.acks > 0, 'ready');
reload(false, false);
const initialAck = idle.acks;
for (let i = 0; i < 10; i++) {
  picture(active, false);
  const m = await active.c.take('picture');
  check(m[12] === 2 && m.readUInt32LE(16) === active.sent, 'preserve');
  await sleep(60);
}
await wait(() => idle.acks > initialAck, 'idle_after_reload');
check(
  sockets.size === 5 && routes.size === 3 && active.initial === server.relay.sessions.get(active.id),
  'reload_drop'
);
log('preserved', { active: active.sent, control: control.received, idleAcks: idle.acks - initialAck });
phase = 'within_grace';
// Both ends and the idle Host lose their TCP connections. The direct
// stream must still deliver ordered frames. A fresh IDR must arrive first.
const count = control.received,
  cutAt = await cut();
await sleep(3000);
unchanged();
check(active.initial === server.relay.sessions.get(active.id) && control.received > count, 'within_grace_state');
const restored = reload(false, false);
await attach(active, true);
await active.c.take('session.resuming');
await host(active);
send(active.h, { type: 'host.session.resume', sessions: [active.id] });
check((await active.h.take('host.session.resumed')).sessionId === active.id, 'host_resume');
check((await active.c.take('session.resumed')).sessionId === active.id, 'client_resume');
await active.h.take('stream.keyframe');
const accept = ms();
picture(active, false);
picture(active, true);
const fresh = await active.c.take('picture'),
  pictureAt = ms();
check(fresh[12] === 2 && fresh.readUInt32LE(16) === active.sent, 'stale_frame');
send(active.c, { type: 'input', event: 'move', x: 0.25, y: 0.5 });
const sent = await active.h.take('input'),
  inputAt = ms();
check(sent.event === 'move' && sent.x === 0.25 && sent.y === 0.5, 'input');
check(pictureAt - restored <= 5000, 'picture_delay');
const acks = idle.acks;
await host(idle);
await wait(() => idle.acks > acks, 'idle_unavailable');
check(active.initial === server.relay.sessions.get(active.id), 'replaced_session');
unchanged();
const delta = (t) => +(t - restored).toFixed(3);
log('resumed', {
  outageMs: +(restored - cutAt).toFixed(3),
  acceptMs: delta(accept),
  pictureMs: delta(pictureAt),
  inputMs: delta(inputAt),
  idleMs: delta(ms()),
  control: control.received - count,
  starts: active.starts
});
phase = 'beyond_grace';
// Use the negotiated 15-second client grace, including the periodic
// sweeper, then prove that an old resume token cannot attach again.
const longCount = control.received,
  since = await cut();
await sleep(15100);
await wait(() => !server.relay.sessions.has(active.id), 'expiry_timeout', 7000);
check(control.received > longCount && server.relay.sessions.size === 1, 'expiry_state');
unchanged();
reload(false, false);
const code = await new Promise((resolve) => {
  const ws = new WebSocket('ws://127.0.0.1:' + via + '/api/v1/sessions/' + active.id, {
    headers: { Authorization: 'Bearer ' + active.client, 'X-Multitap-Resume': active.resume },
    agent: false,
    handshakeTimeout: 3000
  });
  ws.on('open', () => {
    ws.terminate();
    resolve(101);
  });
  ws.on('error', () => resolve(0));
  ws.on('unexpected-response', (_, res) => {
    res.resume();
    resolve(res.statusCode);
  });
});
check(code === 401, 'expired_upgrade_' + code);
log('expired', {
  outageMs: +(ms() - since).toFixed(3),
  status: code,
  control: control.received - longCount,
  remaining: server.relay.sessions.size
});
clearInterval(source);
clearInterval(pulse);
await wait(() => control.sent === control.received, 'control_drain');
unchanged();
closing = true;
for (const s of sockets) s.terminate();
await new Promise((resolve) => proxy.close(resolve));
await new Promise((resolve) => server.close(resolve));
store.close();
log('passed', {
  controlSent: control.sent,
  controlReceived: control.received,
  controlStarts: control.starts,
  activeStarts: active.starts,
  idleStarts: idle.starts
});
