// A viewer without a window: signs in, connects to the desktop as the apps do, keeps what it is sent, and says what it
// saw. Pictures are kept as H.264 files; frames.mjs looks at their pixels where ffmpeg is.
//   node client.mjs <origin> <control> <out folder>
import { appendFileSync, readFileSync, writeFileSync, existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join } from 'node:path';

const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const [origin, control, out] = process.argv.slice(2);
const sleep = ms => new Promise(done => setTimeout(done, ms)), now = () => performance.now();
const api = async (path, options = {}) => {
  const answer = await fetch(origin + path, { ...options, headers: { ...(options.body ? { 'Content-Type': 'application/json' } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}) } });
  const body = await answer.json().catch(() => null); if (!answer.ok) throw Error(`${path} ${answer.status} ${JSON.stringify(body)}`); return body;
};
const state = async () => (await fetch(control + '/state')).json();
const seen = () => existsSync(join(out, 'screen-events.txt')) ? readFileSync(join(out, 'screen-events.txt'), 'utf8').trim().split('\n').filter(Boolean).map(v => JSON.parse(v)) : [];
async function until(what, ms, test, every = 20) { const end = now() + ms, began = now(); for (;;) { const value = await test(); if (value) return { value, ms: Math.round(now() - began) }; if (now() > end) throw Error(`${what}: not within ${ms} ms`); await sleep(every); } }

let token = null;
// One stream. `file`: where the pictures of the present size go.
class Stream {
  constructor(answer) { this.answer = answer; this.infos = []; this.messages = []; this.frames = 0; this.bytes = 0; this.times = []; this.keys = 0; this.sound = 0; this.resume = null; this.file = null; this.epochs = {}; }
  open() {
    const began = now();
    return new Promise((done, fail) => {
      const ws = this.ws = new WebSocket(this.answer.webSocketUrl, { headers: { Authorization: 'Bearer ' + token, ...(this.resume ? { 'X-Multitap-Resume': this.resume } : {}) }, perMessageDeflate: false });
      ws.once('open', () => done(Math.round(now() - began))); ws.once('error', fail); ws.on('close', (code, reason) => { this.closed = { code, reason: String(reason) }; });
      ws.on('message', (data, binary) => binary ? this.media(data) : this.told(JSON.parse(data)));
    });
  }
  told(value) {
    if (value.type === 'stream.info') this.infos.push({ at: now(), ...value });
    else if (value.type === 'session.resume.token' || value.type === 'session.resumed') this.resume = value.token;
    if (!['pong', 'input.ack', 'stream.host'].includes(value.type)) this.messages.push({ at: Math.round(now()), type: value.type, ...(value.reason ? { reason: value.reason } : {}) });
  }
  media(data) {
    if (data[0] === 2) { this.sound++; return; }
    if (data[0] !== 1) return;
    const key = !!(data[1] & 1), epoch = data.readUInt16LE(2); this.frames++; this.bytes += data.length; this.times.push(now()); if (key) this.keys++; this.lastKeyAt = key ? now() : this.lastKeyAt;
    this.epochs[epoch] = (this.epochs[epoch] ?? 0) + 1;
    if (this.file) { if (key && epoch !== this.file.not) this.file.ready = true; if (this.file.ready && this.file.left > 0) { this.file.left--; appendFileSync(this.file.name, data.subarray(12)); } }
  }
  send(value) { this.ws.send(JSON.stringify(value)); }
  get info() { return this.infos.at(-1); }
  // Pictures from the next key frame on, of another epoch than `not`.
  keep(name, count, not = -1) { const path = join(out, name + '.h264'); writeFileSync(path, ''); this.file = { name: path, left: count, ready: false, not }; }
  rate(ms) { const from = now() - ms, inside = this.times.filter(t => t > from); let gap = 0; for (let n = 1; n < inside.length; n++) gap = Math.max(gap, inside[n] - inside[n - 1]); return { fps: +(inside.length * 1000 / ms).toFixed(1), longestGapMs: Math.round(gap) }; }
}

const result = {}, steps = []; let stream;
const viewport = (width, height) => ({ monitor: '0', width, height, fps: 60 });
async function step(name, run) {
  const began = now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 600); }
  row.ms = Math.round(now() - began); console.log(`${(now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, 'client.json'), JSON.stringify({ steps, messages: stream?.messages, infos: stream?.infos, closed: stream?.closed }, null, 1)); return row.ok;
}
const pictures = async (more, ms) => { const before = stream.frames; return (await until(`${more} more pictures`, ms, () => stream.frames >= before + more)).ms; };

await step('signIn', async () => { const answer = await api('/api/v1/auth/login', { method: 'POST', body: JSON.stringify({ username: 'probe', password: 'Probe-desk-1280' }) }); token = answer.sessionToken; const { desktops } = await api('/api/v1/desktops'); result.desktop = desktops[0]; return { name: desktops[0].name, streaming: desktops[0].host?.capabilities?.streaming, monitors: desktops[0].host?.capabilities?.monitors }; });
// A new Host has two virtual monitors; the apps ask for one before a single-window connection (prepareStreamDisplayCount).
const single = d => d.display?.activeCount === 1 && !d.display.stale && !d.display.busy && d.host?.capabilities?.monitors?.length === 1 && d.host.capabilities.monitors[0].id === '0';
await step('oneDisplay', async () => {
  const before = result.desktop.host.capabilities.monitors.length; if (!single(result.desktop)) await api(`/api/v1/desktops/${result.desktop.id}/display`, { method: 'POST', body: JSON.stringify({ count: 1 }) });
  let last; try { const done = await until('one virtual monitor', 32_000, async () => { last = (await api('/api/v1/desktops')).desktops[0]; return single(last) && last; }, 250); result.desktop = done.value; return { before, ms: done.ms }; }
  catch (error) { throw Error(`${error.message} ${JSON.stringify({ display: last?.display, monitors: last?.host?.capabilities?.monitors, reason: last?.host?.capabilities?.viewportFailureReason })}`); }
});
const connected = await step('connect', async () => {
  const caps = result.desktop.host.capabilities, began = now();
  const answer = await api(`/api/v1/desktops/${result.desktop.id}/connect`, { method: 'POST', body: JSON.stringify({ mode: 'stream', options: { maxWidth: 3840, maxHeight: 2160, fps: 60, bitrate: 12_000_000, audio: true, monitor: caps.monitors[0].id },
    resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', initialViewport: { ...viewport(1600, 900), monitor: caps.monitors[0].id }, viewportEncoderLimitsProtocol: 'separate-v1', ...(caps.sessionResumeProtocol ? { sessionResumeProtocol: caps.sessionResumeProtocol } : {}) }) });
  stream = new Stream(answer); stream.keep('first', 120); const opened = await stream.open(), info = await until('stream.info', 60_000, () => { if (stream.closed) throw Error('closed: ' + JSON.stringify(stream.closed)); return stream.info; });
  await until('the first picture', 20_000, () => stream.frames); return { openMs: opened, infoMs: info.ms, firstPictureMs: Math.round(now() - began), width: stream.info.width, height: stream.info.height, source: [stream.info.sourceWidth, stream.info.sourceHeight], resumable: !!caps.sessionResumeProtocol };
});
if (connected) {
  await step('moves', async () => { await pictures(60, 30_000); await sleep(5000); return { ...stream.rate(5000), kbps: Math.round(stream.bytes * 8 / 1000 / ((stream.times.at(-1) - stream.times[0]) / 1000)), sound: stream.sound, desktop: seen().filter(v => v.event === 'size').at(-1) }; });
  await step('input', async () => {
    const before = seen().length, epoch = stream.info.epoch ?? 0, send = value => stream.send({ type: 'input', ...(epoch ? { epoch } : {}), ...value });
    for (const down of [true, false]) { send({ event: 'button', button: 'left', down, x: 0.25, y: 0.75 }); await sleep(60); }
    for (const down of [true, false]) { send({ event: 'key', vk: 65, scan: 30, down, extended: false }); await sleep(60); }
    return (await until('a click and the A key at the desktop', 8000, () => { const got = seen().slice(before), click = got.find(v => v.event === 'button' && v.down), key = got.find(v => v.event === 'key' && v.code === 65 && v.down); return click && key && { click, key }; }));
  });
  for (const [width, height] of [[1280, 800], [1920, 1080]]) await step(`resize ${width}x${height}`, async () => {
    const infos = stream.infos.length; stream.keep(`size-${width}`, 60, stream.info.epoch ?? 0); stream.send({ type: 'stream.resize', requestId: 'probe-' + width, ...viewport(width, height), monitor: stream.answer.initialViewport?.monitor ?? '0' });
    const told = await until('the new size', 30_000, () => stream.infos.length > infos && stream.info.sourceWidth === width && stream.info.sourceHeight === height); const at = stream.frames;
    const first = await until('a picture of the new size', 20_000, () => stream.frames > at); await pictures(30, 20_000);
    return { infoMs: told.ms, pictureMs: told.ms + first.ms, desktop: seen().filter(v => v.event === 'size').at(-1) };
  });
  await step('cut', async () => {
    const { resume } = stream; if (!resume) throw Error('no resume token'); const from = now(); await fetch(control + '/cut', { method: 'POST' }); await until('the socket to end', 5000, () => stream.closed); stream.closed = null;
    const frames = stream.frames; await stream.open(); await until('session.resumed', 5000, () => stream.resume !== resume); await until('a picture', 15_000, () => stream.frames > frames); const ms = Math.round(now() - from); await pictures(30, 10_000); return { pictureAfterMs: ms };
  });
  await step('cutHost', async () => {
    const at = stream.messages.length; await fetch(control + '/cut-host', { method: 'POST' }); const from = now(); await until('session.resuming', 5000, () => stream.messages.slice(at).some(m => m.type === 'session.resuming'));
    await until('session.resumed', 40_000, () => stream.messages.slice(at).some(m => m.type === 'session.resumed')); const ms = Math.round(now() - from); await pictures(30, 15_000); return { resumedAfterMs: ms };
  });
  await step('minute', async () => { await sleep(60_000); if (stream.closed) throw Error(JSON.stringify(stream.closed)); return { ...stream.rate(60_000), frames: stream.frames, keys: stream.keys }; });
  await step('end', async () => { stream.send({ type: 'session.stop' }); await until('the end', 8000, () => stream.closed); await sleep(6000); return { closed: stream.closed, desktop: seen().filter(v => v.event === 'size').at(-1), sessions: (await state()).sessions.length }; });
  await step('again', async () => {
    const monitor = (await api('/api/v1/desktops')).desktops[0].host.capabilities.monitors[0].id, began = now();
    const answer = await api(`/api/v1/desktops/${result.desktop.id}/connect`, { method: 'POST', body: JSON.stringify({ mode: 'stream', options: { maxWidth: 3840, maxHeight: 2160, fps: 60, bitrate: 12_000_000, audio: false, monitor }, resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', initialViewport: { ...viewport(1600, 900), monitor }, viewportEncoderLimitsProtocol: 'separate-v1' }) });
    stream = new Stream(answer); await stream.open(); await until('the first picture', 60_000, () => stream.frames); const ms = Math.round(now() - began); await pictures(30, 15_000); stream.send({ type: 'session.stop' }); return { firstPictureMs: ms };
  });
}
process.exit(steps.every(s => s.ok) ? 0 : 1);
