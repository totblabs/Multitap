// Local, bounded R6 synthetic traffic. See README.md. No URL, secret, or
// output path is accepted. Metrics never contain peer objects or wire data.
import { createRequire } from 'node:module';
import { fork } from 'node:child_process';
import { request } from 'node:http';
import { setTimeout as sleep } from 'node:timers/promises';
import { appendFileSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from 'node:fs';
import { basename, join } from 'node:path';
const { WebSocket } = createRequire(new URL('../../../server/package.json', import.meta.url))('ws');

const options = Object.create(null);
for (const arg of process.argv.slice(2)) {
  const match = /^--(sessions|seconds|previous)=([a-zA-Z0-9_-]+)$/.exec(arg);
  if (!match || options[match[1]]) process.exit(2);
  options[match[1]] = match[2];
}
const sessions = Number(options.sessions), seconds = Number(options.seconds);
const smoke = sessions === 2 && seconds === 12;
if (!(smoke || ([10, 30, 50].includes(sessions) && seconds === 900)) ||
    (sessions > 10) !== Boolean(options.previous)) {
  console.error('Use --sessions=2 --seconds=12, or --sessions=10|30|50 --seconds=900. 30 and 50 require --previous=RUN_DIRECTORY_NAME.');
  process.exit(2);
}
const results = join(import.meta.dirname, '../../../.artifacts/quality/relay-load');
mkdirSync(results, { recursive: true });
const directory = mkdtempSync(join(results, 'run-' + sessions + '-' + Date.now() + '-'));
const run = basename(directory), output = join(directory, 'events.jsonl');
const began = performance.now(), mib = 1024 * 1024, bytes = 8192, fps = 60, holdMs = 3000, noticeMs = 250;
const now = () => performance.now();
const round = x => Math.round(x * 1000) / 1000;
let stage = 'setup', child, peers = [], finished = false, startWall, outageMs, base, httpPort;
const result = { run, sessions, seconds, smoke, fps, frameBytes: bytes, holdMs,
  previous: options.previous ?? null, kind: 'R6-loopback-WS-synthetic-v2' };
const stats = { samples: 0, cpuMs: 0, sampleMs: 0, maxCpuPercentOneCore: 0,
  peakBrokerRssBytes: 0, maxBrokerSampledQueueBytes: 0, maxHostQueueBytes: 0, queueSamples: 0 };
function log(event, data = {}) {
  appendFileSync(output, JSON.stringify({ utc: new Date().toISOString(), ms: round(now() - began), stage, event, ...data }) + '\n');
}
function summary(values) {
  if (!values.length) return { count: 0 };
  const ordered = [...values].sort((a,b) => a-b);
  return { count: values.length, p50: round(ordered[Math.ceil(values.length * .5)-1]),
    p95: round(ordered[Math.ceil(values.length * .95)-1]), max: round(ordered.at(-1)) };
}
const latencies = index => summary(peers.map(p => p.first[index]).filter(Number.isFinite));
const sum = key => peers.reduce((a,p) => a + p[key], 0);
function finish(code) {
  if (finished) return;
  finished = true;
  if (code && child && child.exitCode === null) child.kill();
  const object = { ...result, status: code ? 'failed' : 'passed', code, stage,
    elapsedMs: round(now()-began), initialFirstMs: latencies(0), resumeFirstMs: latencies(1),
    acceptedInputs: sum('inputs'), inputResets: sum('resets'), sessionStarts: sum('starts'),
    framesSent: sum('sent'), framesReceived: sum('received'), receivedBytes: sum('received') * bytes,
    broker: { ...stats, meanCpuPercentOneCore: stats.sampleMs ? round(stats.cpuMs / stats.sampleMs * 100) : null },
    peerIndex: peers.map(p => ({ index: p.index, firstMs: p.first.map(round), sent: p.sent,
      received: p.received, resets: p.resets, starts: p.starts, inputs: p.inputs }))
  };
  try {
    log('end', { code, status: object.status });
    writeFileSync(join(directory, 'report.json'), JSON.stringify(object, null, 2) + '\n', { flag: 'wx' });
    console.log(JSON.stringify({ run, status: object.status, stage, code, frames: object.framesReceived,
      initial: object.initialFirstMs, resume: object.resumeFirstMs }));
  } catch { process.exit(3); }
  process.exit(code ? 1 : 0);
}
function check(ok, code) { if (!ok) finish(code); }
process.on('uncaughtException', () => finish('runner_exception'));
process.on('unhandledRejection', () => finish('runner_rejection'));
process.on('SIGINT', () => finish('interrupted'));
process.on('SIGTERM', () => finish('terminated'));
setTimeout(() => finish('wall_timeout'), seconds * 1000 + 45000).unref();
async function waitFor(condition, code, ms = 5000) {
  const limit = now() + ms;
  while (!condition()) {
    check(now() < limit, code);
    await sleep(5);
  }
}
function phase(name) {
  stage = name;
  log('phase');
}
console.log(JSON.stringify({ run, sessions, seconds }));
log('begin', result);
if (options.previous) {
  check(/^run-(10|30)-\d{13}-[A-Za-z0-9_-]{6}$/.test(options.previous), 'bad_prior_name');
  try { base = JSON.parse(readFileSync(join(results, options.previous, 'report.json'), 'utf8')); }
  catch { finish('missing_prior_report'); }
  check(base.kind === result.kind && base.status === 'passed' && base.run === options.previous &&
    base.sessions === (sessions === 30 ? 10 : 30) && base.seconds === seconds &&
    base.fps === fps && base.frameBytes === bytes && base.initialFirstMs.p95 > 0 &&
    base.resumeFirstMs.p95 > 0, 'invalid_prior_stage');
}

let mark = '', lastBytes = 0, lastRateAt = now();
child = fork(new URL('./broker.mjs', import.meta.url), [String(sessions)], {
  env: { SystemRoot: process.env.SystemRoot }, windowsHide: true,
  execArgv: [], stdio: ['ignore','ignore','ignore','ipc']
});
child.on('error', () => finish('broker_spawn_failed'));
child.on('exit', code => check(stage === 'done' && code === 0 && mark === 'done', 'broker_exit'));
child.on('message', m => {
  if (m.type === 'failure') return finish(/^[a-z_]{1,48}$/.test(m.code) ? m.code : 'broker_failed');
  if (m.type === 'cleanup') {
    result.cleanup = { sessionsAtClose: m.sessions, hostsAtClose: m.hosts, elapsedMs: round(m.ms) };
    log('cleanup', result.cleanup);
    return;
  }
  if (m.type === 'resource') {
    const at = now(), received = sum('received') * bytes;
    const percent = 100 * m.cpuMs / m.ms;
    stats.samples++; stats.cpuMs += m.cpuMs; stats.sampleMs += m.ms;
    stats.peakBrokerRssBytes = Math.max(stats.peakBrokerRssBytes, m.rssBytes);
    stats.maxBrokerSampledQueueBytes = Math.max(stats.maxBrokerSampledQueueBytes, m.queueHigh);
    stats.maxCpuPercentOneCore = Math.max(stats.maxCpuPercentOneCore, round(percent));
    stats.queueSamples += m.queueSamples;
    log('sample', { cpuPercentOneCore: round(percent), sampleMs: round(m.ms), rssBytes: m.rssBytes,
      queuePeakBytes: m.queueHigh, queueSamples: m.queueSamples, sessions: m.sessions,
      clients: m.clients, hosts: m.hosts, receivedBytes: received,
      payloadMbps: round((received-lastBytes) * .008 / (at-lastRateAt)) });
    lastRateAt = at; lastBytes = received;
    check(process.memoryUsage.rss() < 512 * mib, 'generator_memory_limit');
    return;
  }
  if (m.type === 'ready') {
    check(m.peers.length === sessions && Number.isInteger(m.port) && m.port > 0 && m.port < 65536, 'broker_setup');
    result.version = m.version; httpPort = m.port;
    if (base) check(base.version === result.version, 'version_changed');
    peers = m.peers.map(p => ({ ...p, first: [], sent: 0, received: 0, inputs: 0, starts: 0,
      resets: 0, generation: 0, tokenCount: 0, keyframes: 0, lastPicture: 0 }));
  }
  mark = m.type;
});
async function command(name) {
  mark = ''; child.send(name);
  await waitFor(() => mark === name, 'broker_ack_timeout');
}
await waitFor(() => mark === 'ready', 'broker_start_timeout', 10000);

const capabilities = { service: true, interactiveSession: true, streaming: true,
  virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1' };
const info = { type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1920,
  sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
const intended = new WeakSet();
function socket(path, headers, receive) {
  const ws = new WebSocket('ws://127.0.0.1:' + httpPort + '/api/v1/' + path, {
    headers, agent: false, perMessageDeflate: false, followRedirects: false, handshakeTimeout: 5000
  });
  ws.on('message', (data, binary) => receive(binary ? data : JSON.parse(data.toString())));
  ws.on('error', () => finish('socket_error'));
  ws.on('unexpected-response', () => finish('upgrade_refused'));
  ws.on('close', () => check(intended.has(ws), 'unexpected_close'));
  return ws;
}
const send = (ws, msg) => ws.send(JSON.stringify(msg));
let launchAt;
function frame(p, key) {
  const b = Buffer.alloc(bytes);
  b[0] = 1; b[1] = key ? 1 : 0;
  b.writeUInt32LE(p.index, 12); b.writeUInt32LE(p.generation, 16); b.writeUInt32LE(++p.sent, 20);
  p.sender.send(b);
  stats.maxHostQueueBytes = Math.max(stats.maxHostQueueBytes, p.sender.bufferedAmount);
  check(p.sender.bufferedAmount < 4 * mib, 'host_queue_limit');
}
function host(p) {
  p.sender = socket('hosts/channel', { Authorization: 'Host ' + p.host,
    'X-Multitap-Host-Protocol': 'capabilities-v1', 'X-Multitap-Host-Machine': p.machineUuid }, m => {
    if (m.type === 'host.capabilities.ack') {
      check(m.accepted && !p.ready, 'capabilities_refused');
      p.ready = true; return;
    }
    if (m.type === 'host.heartbeat.ack') return;
    check(m.sessionId === p.id || (m.type === 'input' && m.sessionId === undefined), 'host_wrong_session');
    if (m.type === 'session.start') {
      check(++p.starts === 1 && stage === 'initial', 'unexpected_start');
      send(p.sender, info); frame(p, true);
    } else if (m.type === 'input.reset') {
      if (stage === 'closing') { check(!p.endReset, 'duplicate_end_reset'); p.endReset = true; }
      else check(++p.resets === 1 && stage === 'outage', 'unexpected_reset');
    } else if (m.type === 'input') {
      check(m.event === 'move' && m.x === (p.generation === 1 ? .25 : .75) && m.y === p.index/64 &&
        ++p.inputs === p.generation, 'input_marker');
    } else if (m.type === 'stream.keyframe') {
      check(++p.keyframes === 1 && stage === 'resume', 'unexpected_key_request');
      frame(p, true);
    } else if (m.type === 'session.stop') {
      check(stage === 'closing' && !p.stopped, 'unexpected_stop'); p.stopped = true;
    } else finish('unexpected_host_message');
  });
  p.sender.once('open', () => send(p.sender, { type: 'host.capabilities', capabilities }));
}
function attach(p, resumed) {
  p.generation++;
  p.receiver = socket('sessions/' + p.id, { Authorization: 'Bearer ' + p.client,
    ...(resumed ? { 'X-Multitap-Resume': p.token } : {}) }, m => {
    if (Buffer.isBuffer(m)) {
      const first = p.first.length < p.generation;
      check(m.length === bytes && m[0] === 1 && m[1] === Number(first) &&
        m.readUInt32LE(12) === p.index && m.readUInt32LE(16) === p.generation &&
        m.readUInt32LE(20) === p.received + 1, 'frame_marker');
      p.lastPicture = now(); p.received++;
      if (first) {
        check(p.informed && p.tokenCount === p.generation, 'missing_preamble');
        p.first.push(p.lastPicture - launchAt);
        send(p.receiver, { type: 'input', event: 'move', x: resumed ? .75 : .25, y: p.index/64 });
      }
    } else if (m.type === 'stream.info' && !resumed && !p.informed) {
      p.informed = true;
    } else if (m.type === (resumed ? 'session.resumed' : 'session.resume.token')) {
      check(m.sessionId === p.id && /^[A-Za-z0-9_-]{43}$/.test(m.token) && m.token !== p.token &&
        ++p.tokenCount === p.generation, 'resume_marker');
      p.token = m.token;
    } else finish('unexpected_client_message');
  });
}
function connect(p) {
  const body = JSON.stringify({ mode: 'stream', sessionResumeProtocol: 'session-resume-v1' });
  const req = request({ host: '127.0.0.1', port: httpPort, agent: false, method: 'POST',
    path: '/api/v1/desktops/' + p.desktop + '/connect', headers: { Origin: 'https://fixture.invalid',
      Authorization: 'Bearer ' + p.client, 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) }
  }, res => {
    check(res.statusCode === 200, 'connect_refused');
    let data = '';
    res.on('data', chunk => { data += chunk; check(data.length < 65536, 'grant_size'); });
    res.on('end', () => {
      const grant = JSON.parse(data);
      check(/^[a-f0-9-]{36}$/.test(grant.sessionId), 'invalid_grant');
      p.id = grant.sessionId; attach(p, false);
    });
  });
  req.on('error', () => finish('connect_error'));
  req.end(body);
}

phase('hosts');
peers.forEach(host);
await waitFor(() => peers.every(p => p.ready), 'hosts_timeout');
const pulse = setInterval(() => {
  for (const p of peers) send(p.sender, { type: 'host.heartbeat', capabilities });
}, 10_000);
async function launch(resume) {
  const generation = resume ? 2 : 1;
  phase(resume ? 'resume' : 'initial');
  launchAt = now();
  peers.forEach(p => resume ? attach(p, true) : connect(p));
  await waitFor(() => peers.every(p => p.first.length === generation && p.inputs === generation), 'first_timeout');
  const first = latencies(generation - 1);
  log('first', first);
  check(first.p95 <= 5000, 'first_limit');
  if (base) {
    const limit = resume ? base.resumeFirstMs.p95 : base.initialFirstMs.p95;
    // Twice the stage before stops the run only where somebody would notice (README.md, 12-20).
    result[resume ? 'resumeRatio' : 'initialRatio'] = round(first.p95 / limit);
    check(first.p95 <= Math.max(2 * limit, noticeMs), resume ? 'resume_regression' : 'initial_regression');
  }
  await command(stage);
}
// One scheduling slot per target period, missed slots never cause extra sends.
async function traffic(name, until) {
  phase(name);
  const then = now(), period = 1000 / fps;
  let slot = 0, sent = 0;
  while (now() < until) {
    const at = now(), due = Math.floor((at - then) / period);
    if (due > slot) {
      slot = due; sent++;
      for (const p of peers) {
        check(at - p.lastPicture < 2000, 'picture_stalled');
        frame(p, false);
      }
    }
    await sleep(Math.max(1, Math.min(then + (slot+1) * period, until) - now()));
  }
  const elapsed = now() - then;
  await waitFor(() => peers.every(p => p.received === p.sent), 'drain_timeout', 2000);
  const actualFps = sent * 1000 / elapsed;
  const stats = { durationMs: round(elapsed), framesPerSession: sent, fps: round(actualFps),
    payloadMbps: round(bytes * actualFps * sessions * 8 / 1e6) };
  result[name] = stats; log('traffic', stats);
  check(actualFps >= 0.95 * fps, 'under_target_load');
}
await launch(false);
startWall = now();
await traffic('before', startWall + seconds * 500);
phase('outage');
const cut = now();
for (const p of peers) { intended.add(p.receiver); p.receiver.terminate(); }
await waitFor(() => peers.every(p => p.resets === 1 && p.receiver.readyState === WebSocket.CLOSED), 'detach_timeout');
while (now() - cut < holdMs) await sleep(Math.max(1, holdMs - (now() - cut)));
outageMs = now() - cut;
result.outageMs = round(outageMs);
log('resume_window', { outageMs: result.outageMs });
await launch(true);
await traffic('after', startWall + seconds * 1000);
result.wallMs = round(now()-startWall);
result.endToEndPayloadMbps = round(sum('received') * bytes * .008 / result.wallMs);
check(stats.samples > 0 && stats.queueSamples > 0, 'no_resource_samples');
await command('check');
await command('drain');
clearInterval(pulse);
check(sum('sent') === sum('received') && peers.every(p => p.inputs === 2 && p.starts === 1 && p.resets === 1), 'peer_totals');
phase('closing');
for (const p of peers) { intended.add(p.receiver); p.receiver.close(1000); }
await waitFor(() => peers.every(p => p.endReset && p.stopped && p.receiver.readyState === WebSocket.CLOSED), 'stop_timeout');
for (const p of peers) { intended.add(p.sender); p.sender.close(1000); }
await waitFor(() => peers.every(p => p.sender.readyState === WebSocket.CLOSED), 'host_close_timeout');
phase('done');
await command('done');
await waitFor(() => child.exitCode === 0, 'broker_close_timeout');
check(result.cleanup, 'missing_cleanup'); finish(null);
