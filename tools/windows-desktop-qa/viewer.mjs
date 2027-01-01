// A viewer without a window, shared by client.mjs and soak.mjs: signs in, connects to the desktop as the apps do, and
// keeps count of (and, when asked, the bytes of) the pictures it is sent.
//   node client.mjs|soak.mjs <origin> <control> <out folder> ...
import { appendFileSync, readFileSync, rmSync, writeFileSync, existsSync } from 'node:fs';
import { execFile, spawn } from 'node:child_process';
import { createRequire } from 'node:module';
import { join } from 'node:path';
import { AppSide } from './udp-view.mjs';

const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const [origin, control] = process.argv.slice(2);
export const out = process.argv[4];
export const sleep = ms => new Promise(done => setTimeout(done, ms)), now = () => performance.now();
let token = null;
export const api = async (path, body, method = body ? 'POST' : 'GET') => {
  const answer = await fetch(origin + path, { method, body: body && JSON.stringify(body), headers: { ...(body ? { 'Content-Type': 'application/json' } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}) } });
  const value = await answer.json().catch(() => null); if (!answer.ok) throw Error(`${path} ${answer.status} ${JSON.stringify(value)}`); return value;
};
export const state = async () => (await fetch(control + '/state')).json();
export const act = name => fetch(`${control}/${name}`, { method: 'POST' });
const hostVersion = () => process.env.HOST_VERSION.split('.').reduce((sum, n) => sum * 1000 + Number(n), 0);
// A Host from 1.1.91 on reaches the windows of SYSTEM processes; one from 1.1.108 on puts the layout of its stream back when Windows lays the displays out anew.
const reachesSystem = () => hostVersion() >= 1_001_091;
export const keepsLayout = () => hostVersion() >= 1_001_108;
const task = name => new Promise((done, fail) => execFile('schtasks.exe', ['/run', '/tn', name], error => error ? fail(error) : done()));
// Windows lays its displays out anew (layout.ps1), or with 'read' only says how they are; `line` gets each row as it comes.
export const layout = (how, line = () => {}, limitMs = 20_000) => new Promise((done, fail) => {
  const rows = [], run = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(import.meta.dirname, 'layout.ps1'), how, String(limitMs)], { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true }); let rest = '', errors = '';
  run.stderr.on('data', data => { errors += data; }); run.stdout.on('data', data => { const parts = (rest + data).split(/\r?\n/); rest = parts.pop(); for (const part of parts.filter(Boolean)) { const row = JSON.parse(part); rows.push(row); line(row); } });
  run.on('error', fail); run.on('close', code => code || !rows.length ? fail(Error(`layout.ps1 ${code}: ${errors.slice(-400)}`)) : done(rows));
});
export const displays = async () => (await layout('read'))[0].displays;
const became = rows => { const set = rows.find(r => r.event === 'set'), end = rows.at(-1); return { set: set?.code, setMs: set?.ms, changed: end.changed, backMs: end.backMs, layouts: rows.filter(r => r.displays).map(r => [r.at, ...r.displays]) }; };
// What screen.ps1 wrote down at the desktop.
export const seen = () => existsSync(join(out, 'screen-events.txt')) ? readFileSync(join(out, 'screen-events.txt'), 'utf8').trim().split('\n').filter(Boolean).map(v => JSON.parse(v)) : [];
export async function until(what, ms, test, every = 20) { const began = now(); for (;;) { const value = await test(); if (value) return { value, ms: Math.round(now() - began) }; if (now() - began > ms) throw Error(`${what}: not within ${ms} ms`); await sleep(every); } }

export async function signIn() { token = null; token = (await api('/api/v1/auth/login', { username: 'probe', password: 'Probe-desk-1280' })).sessionToken; }
export async function signOut() { await api('/api/v1/auth/logout', {}); token = null; }
export const desktop = async () => (await api('/api/v1/desktops')).desktops[0];
// A new Host has two virtual monitors; the apps ask for one before a single-window connection (prepareStreamDisplayCount).
// After a viewer that vanished, the desktop says for a moment that it puts its own screens back (sessionCleanup).
export const settled = d => d.sessionCleanup?.pending !== true && d.host?.capabilities?.virtualMonitorControl === true && d.display?.supported !== false;
const single = d => settled(d) && d.display?.activeCount === 1 && !d.display.stale && !d.display.busy && d.host?.capabilities?.monitors?.length === 1 && d.host.capabilities.monitors[0].id === '0';
export async function oneDisplay() {
  let last = (await until('the desktop to be free', 45_000, async () => { const d = await desktop(); return settled(d) && d; }, 250)).value; const before = last.host.capabilities.monitors.length; if (!single(last)) await api(`/api/v1/desktops/${last.id}/display`, { count: 1 });
  try { const done = await until('one virtual monitor', 32_000, async () => single(last = await desktop()), 250); return { before, ms: done.ms }; }
  catch (error) { throw Error(`${error.message} ${JSON.stringify({ display: last.display, monitors: last.host?.capabilities?.monitors, reason: last.host?.capabilities?.viewportFailureReason })}`); }
}

const viewport = (width, height) => ({ monitor: '0', width, height, fps: 60 });
// One stream. `file`: where the pictures of the present size go.
class Stream {
  constructor(answer) { this.answer = answer; this.infos = []; this.messages = []; this.frames = 0; this.bytes = 0; this.times = []; this.keys = 0; this.sound = 0; this.resume = null; this.file = null; this.began = now(); }
  open() {
    const began = now();
    return new Promise((done, fail) => {
      const ws = this.ws = new WebSocket(this.answer.webSocketUrl, { headers: { Authorization: 'Bearer ' + token, ...(this.resume ? { 'X-Multitap-Resume': this.resume } : {}) }, perMessageDeflate: false });
      ws.once('open', () => done(Math.round(now() - began))); ws.on('error', error => { this.error = String(error.message ?? error); fail(error); });
      ws.on('close', (code, reason) => { if (this.ws === ws) this.app?.close(); if (this.ws === ws) this.closed = { code, reason: String(reason), at: Math.round(now()), ...(this.error ? { error: this.error } : {}) }; });
      ws.on('message', (data, binary) => binary ? this.media(data) : this.told(JSON.parse(data)));
    });
  }
  told(value) {
    if (this.app && (value.type === 'udp.grant' || value.type === 'udp.key')) return this.app.told(value);
    if (value.type === 'stream.info') { this.infos.push({ at: now(), ...value }); if (this.infos.length > 50) this.infos.shift(); }
    else if (value.type === 'session.resume.token' || value.type === 'session.resumed') this.resume = value.token ?? this.resume; // no token: the Host came back, not this viewer
    if (value.type === 'session.resuming') this.resumings = (this.resumings ?? 0) + 1;
    if (value.type === 'session.resumed') this.resumed = (this.resumed ?? 0) + 1;
    if (value.type === 'stream.resize.failed') this.refused = { ...value, at: now() };
    // Whether the Host sees a sound device on the desktop (virtual-speaker-v1), each change once.
    if (value.type === 'stream.stats' && typeof value.soundDevice === 'boolean' && this.devices?.at(-1)?.there !== value.soundDevice) (this.devices ??= []).push({ there: value.soundDevice, at: now() });
    // How the desktop's pointer stands while the mouse is held (pointer-hold-v1); the time is hold.mjs's.
    if (value.type === 'pointer.held') (this.words ??= []).push({ ...value, at: Number(process.hrtime.bigint()) / 1e6 });
    // What the Host says of Windows' lock (lock-stream-v1), and with which picture of this stream.
    if (value.type === 'stream.lock') { (this.locks ??= []).push({ state: value.state, at: now(), frames: this.frames }); this.onLock?.(value.state); }
    if (!['pong', 'input.ack', 'stream.host', 'stream.stats'].includes(value.type)) { this.messages.push({ at: Math.round(now()), type: value.type, ...(value.reason ? { reason: value.reason } : {}) }); if (this.messages.length > 500) this.messages.shift(); }
  }
  media(data) {
    if (data[0] === 2) { this.sound++; this.heard?.push([now(), data]); return; }
    if (data[0] !== 1) return; this.app?.came(data);
    const key = !!(data[1] & 1), epoch = data.readUInt16LE(2); this.frames++; this.bytes += data.length; this.epoch = epoch; this.times.push(now()); if (key) this.keys++;
    if (this.times.length > 20_000) this.times.splice(0, 10_000);
    // The kept pictures are of one size: the next one the desktop is given ends them.
    if (this.file) { if (key && epoch !== this.file.not && !this.file.ready) { this.file.ready = true; this.file.epoch = epoch; } if (this.file.ready && epoch !== this.file.epoch) this.file.left = 0; if (this.file.ready && this.file.left > 0) { this.file.left--; appendFileSync(this.file.name, data.subarray(12)); appendFileSync(this.file.name + '.at', Date.now() + '\n'); } }
  }
  send(value) { this.ws.send(JSON.stringify(value)); }
  get info() { return this.infos.at(-1); }
  // Pictures from the next key frame on, of another epoch than `not`; <what>-<width>x<height>.h264, for frames.mjs, and
  // beside it when each came.
  keep(what, width, height, count, not = -1) { const path = join(out, `${what}-${width}x${height}.h264`); writeFileSync(path, ''); writeFileSync(path + '.at', ''); this.file = { name: path, left: count, ready: false, not }; }
  rate(ms) { const from = now() - ms, inside = this.times.filter(t => t > from); let gap = 0; for (let n = 1; n < inside.length; n++) gap = Math.max(gap, inside[n] - inside[n - 1]); return { fps: +(inside.length * 1000 / ms).toFixed(1), longestGapMs: Math.round(gap) }; }
  live() { if (this.closed) throw Error('the stream ended: ' + JSON.stringify(this.closed)); return true; }
  async pictures(more, ms) { const before = this.frames; return (await until(`${more} more pictures`, ms, () => this.live() && this.frames >= before + more)).ms; }

  async click() {
    const before = seen().length;
    for (const down of [true, false]) { this.send({ type: 'input', event: 'button', button: 'left', down, ...this.at(0.25, 0.75) }); await sleep(60); }
    for (const down of [true, false]) { this.send({ type: 'input', event: 'key', vk: 65, scan: 30, down, extended: false, ...this.at() }); await sleep(60); }
    return (await until('a click and the A key at the desktop', 8000, () => { const got = seen().slice(before), click = got.find(v => v.event === 'button' && v.down), key = got.find(v => v.event === 'key' && v.code === 65 && v.down); return click && key && { click, key }; })).value;
  }
  // What an input at a place of the picture says besides itself.
  at(x, y) { const epoch = this.info.epoch ?? 0; return { ...(epoch ? { epoch } : {}), ...(x === undefined ? {} : { x, y }) }; }
  // A window of a SYSTEM process is in front (above.ps1), as when Windows asks before it installs a driver. The pointer
  // goes there, then one click and one key, as a person gives them after reading it; then the desktop's own window gets its click and key as before.
  async above() {
    const version = process.env.HOST_VERSION, able = reachesSystem();
    const before = seen().length, got = event => seen().slice(before).filter(v => v.event === event), close = join(out, 'above-close'); rmSync(close, { force: true });
    await task('MultitapProbeAbove');
    const shown = (await until('the window above', 40_000, () => got('aboveShown')[0])).value; if (!shown.system) throw Error('its process is not SYSTEM');
    await sleep(1500); this.send({ type: 'input', event: 'move', ...this.at(0.62, 0.25) }); await sleep(600);
    for (const down of [true, false]) { this.send({ type: 'input', event: 'button', button: 'left', down, ...this.at(0.62, 0.25) }); await sleep(60); }
    await sleep(300);
    for (const down of [true, false]) { this.send({ type: 'input', event: 'key', vk: 73, scan: 23, down, extended: false, ...this.at() }); await sleep(60); }
    const taken = { button: () => got('aboveButton').some(v => v.down) && got('aboveButton').some(v => !v.down), key: () => got('aboveKey').some(v => v.code === 73 && v.down) && got('aboveKey').some(v => v.code === 73 && !v.down) };
    const reached = await until('the click and the key', 5000, () => taken.button() && taken.key()).then(v => v.ms, () => false);
    writeFileSync(close, ''); await until('the window above to close', 10_000, () => got('aboveClosed')[0]); await sleep(300);
    if (reached === false && able) throw Error(`the window of a SYSTEM process got${taken.button() ? '' : ' no click'}${taken.key() ? '' : ' no key'}`);
    if (reached !== false && !able) throw Error('a Host before 1.1.91 reached it: this test proves nothing');
    return { reached: reached !== false, version, after: await this.click() };
  }
  // The question itself: a SYSTEM process stores a driver (.inf) of a publisher this Windows does not trust yet, and
  // Windows asks ("Would you like to install this device software?"). It is answered with a click on Install in the stream.
  async question(driver) {
    const able = reachesSystem(), before = seen().length, got = event => seen().slice(before).filter(v => v.event === event), answered = [], refuse = join(out, 'question-refuse'), close = join(out, 'question-close');
    for (const file of [refuse, close]) rmSync(file, { force: true });
    writeFileSync(join(out, 'question-driver.txt'), driver); await task('MultitapProbeQuestion'); await until('the watcher', 40_000, () => got('questionWatch')[0]);
    for (;;) {
      const n = answered.length; await until('a question or the end', 60_000, () => got('questionEnd')[0] || got('question').length > n, 100); const asks = got('question')[n]; if (!asks) break;
      await sleep(1500); this.live(); const [px, py] = asks.buttons.Install, { sourceWidth, sourceHeight } = this.info, place = this.at(px / (sourceWidth - 1), py / (sourceHeight - 1));
      this.send({ type: 'input', event: 'move', ...place }); await sleep(150); for (const down of [true, false]) { this.send({ type: 'input', event: 'button', button: 'left', down, ...place }); await sleep(60); }
      const ms = await until('the answer', 8000, () => got('questionGone').length > n).then(v => v.ms, () => false);
      answered.push({ process: asks.process, user: asks.user, reached: ms !== false, ms });
      if (ms === false) { writeFileSync(refuse, ''); await until('the question to go away', 30_000, () => got('questionGone').length > n); }
    }
    writeFileSync(close, ''); const exit = got('questionEnd')[0]?.exit ?? null; if (!answered.length) throw Error(`Windows asked nothing (pnputil ended with ${exit})`); if (!answered.every(a => a.user === 'SYSTEM')) throw Error('not a window of SYSTEM: ' + JSON.stringify(answered));
    const value = { exit, answered, after: await this.click() };
    if (able && !answered.every(a => a.reached)) throw Error('the question did not take the click: ' + JSON.stringify(value)); if (!able && answered.some(a => a.reached)) throw Error('a Host before 1.1.91 reached it: this test proves nothing'); return value;
  }
  async size(width, height, keep) {
    const infos = this.info; if (keep) this.keep(keep, width, height, 60, infos.epoch ?? 0);
    // A size that comes while the one before it is being made is refused; the apps ask again, so does this.
    let asked = 0, id = ''; const ask = () => { asked = now(); id = 'probe-' + Math.round(asked); this.send({ type: 'stream.resize', requestId: id, ...viewport(width, height) }); }; ask();
    const told = await until('the new size', 30_000, () => {
      if (this.refused?.requestId === id && this.refused.unchanged === true && ['resize_in_progress', 'resize_rate_limited'].includes(this.refused.reason) && now() - asked > 500) ask();
      return this.live() && this.info !== infos && this.info.sourceWidth === width && this.info.sourceHeight === height;
    }), at = this.frames;
    const first = await until('a picture of the new size', 20_000, () => this.live() && this.frames > at); await this.pictures(20, 20_000);
    return { infoMs: told.ms, pictureMs: told.ms + first.ms };
  }
  // The viewer's own connection breaks; it comes back after `away` ms.
  async cut(away = 0) {
    const { resume } = this; if (!resume) throw Error('no resume token'); const from = now(); await act('cut'); await until('the socket to end', 5000, () => this.closed); this.closed = null; if (away) await sleep(away);
    const frames = this.frames, back = now(); await this.open(); await until('session.resumed', 5000, () => this.live() && this.resume !== resume); await until('a picture', 15_000, () => this.live() && this.frames > frames);
    const ms = Math.round(now() - (away ? back : from)); await this.pictures(20, 10_000); return ms;
  }
  // Windows lays its displays out anew by itself: the desktop's own display is on again beside the one this stream shows, or in its place.
  // The Host puts the stream's layout back and the same connection goes on. A layout Windows does not know changes nothing: told, not judged.
  async laidOut(how) {
    const from = now(), told = became(await layout(how)); this.live(); if (!told.changed) return told; if (told.backMs === null) throw Error('the layout of the stream did not come back: ' + JSON.stringify(told));
    const { longestGapMs } = this.rate(now() - from); await this.pictures(30, 20_000); return { ...told, longestGapMs, after: await this.click() };
  }
  // The same, and the stream ends `wait` ms after Windows changed the layout: the desktop must have its own displays again, those of `own`.
  async endLaidOut(how, wait, own) {
    let end; const told = became(await layout(how, row => { if (row.event === 'set') end = sleep(wait).then(() => this.stop()).then(closed => ({ closed }), error => ({ error })); }, 6000)), { closed, error } = await end; if (error) throw error;
    let last; const { ms } = await until('the end of the stream', 25_000, async () => JSON.stringify(last = await displays()) === JSON.stringify(own), 250).catch(() => { throw Error(`the desktop is left with ${JSON.stringify(last)}, not ${JSON.stringify(own)}: ${JSON.stringify(told)}`); });
    return { ...told, closed, ownAgainMs: ms };
  }
  // The F key and the left button go down at the desktop. letGo(): the person lets go, also while nothing passes it on.
  async hold() {
    const before = seen().length, last = (event, mine) => seen().slice(before).findLast(v => v.event === event && mine(v))?.down, down = () => [last('key', v => v.code === 70), last('button', v => v.button === 'Left')];
    const tell = on => { this.send({ type: 'input', event: 'key', vk: 70, scan: 33, down: on, extended: false, ...this.at() }); this.send({ type: 'input', event: 'button', button: 'left', down: on, ...this.at(0.25, 0.75) }); };
    tell(true); await until('a held key and button at the desktop', 8000, () => down().every(v => v === true));
    return { letGo: () => tell(false), stays: () => { if (!down().every(v => v === true)) throw Error('what is still held was let go of'); }, up: async () => (await until('the key and the button up at the desktop', 8000, () => down().every(v => v === false))).ms };
  }
  // The Host's line breaks while a key and a button are down. holding: 'lets go', the person lets go of them before the
  // Host is back; 'keeps', afterwards (a drag goes on). Nothing is held without it.
  async cutHost(holding = null) {
    const held = holding && await this.hold(), away = this.resumings ?? 0, was = this.resumed ?? 0; if (held) await sleep(2000); const from = now(); await act('cut-host');
    if (holding === 'lets go') { await until('session.resuming', 5000, () => this.live() && (this.resumings ?? 0) > away); held.letGo(); }
    await until('session.resumed', 40_000, () => this.live() && (this.resumed ?? 0) > was); const ms = Math.round(now() - from); if (!held) { await this.pictures(20, 15_000); return ms; }
    if (holding === 'keeps') { await this.pictures(20, 15_000); await sleep(1000); held.stays(); held.letGo(); }
    const upMs = await held.up(); await this.pictures(20, 15_000); return { resumedAfterMs: ms, upMs };
  }
  // The server stops and another one starts `away` ms later. The viewer asks again as the apps do; the stream is the same one.
  async restart(away = 3000) {
    const { resume } = this; if (!resume) throw Error('no resume token'); const from = now(), answer = act(`restart?away=${away}`).then(v => v.json()); await until('the socket to end', 5000, () => this.closed);
    const ended = this.closed, frames = this.frames; let dials = 0, wait = 250;
    for (;;) { this.closed = null; dials++; try { await this.open(); break; } catch (error) { if (now() - from > 15_000) throw Error(`not again within 15 s: ${error.message}`); await sleep(wait); wait = Math.min(1000, wait * 2); } }
    await until('session.resumed', 5000, () => this.live() && this.resume !== resume); const resumedMs = Math.round(now() - from); await until('a picture', 30_000, () => this.live() && this.frames > frames); const pictureMs = Math.round(now() - from);
    await this.pictures(20, 10_000); return { ended, dials, resumedMs, pictureMs, server: await answer };
  }
  async stop() { this.send({ type: 'session.stop' }); await until('the end', 8000, () => this.closed); return this.closed; }
}
// Two virtual monitors, and a stream that shows each in a window of its own ("all monitors" in the app).
export async function twoDisplays() {
  let last = (await until('the desktop to be free', 45_000, async () => { const d = await desktop(); return settled(d) && d; }, 250)).value;
  const two = d => settled(d) && d.display?.activeCount === 2 && !d.display.stale && !d.display.busy && d.host.capabilities.monitors?.length === 2;
  if (!two(last)) await api(`/api/v1/desktops/${last.id}/display`, { count: 2 });
  const done = await until('two virtual monitors', 32_000, async () => two(last = await desktop()), 250); return { ms: done.ms, monitors: last.host.capabilities.monitors.map(m => m.id) };
}
class Tracks extends Stream {
  constructor(answer) { super(answer); this.tracks = {}; this.cursors = 0; }
  told(value) {
    super.told(value);
    if (value.type === 'stream.tracks.info') { this.layout = value; this.readied = false; for (const t of value.tracks) { const own = this.tracks[t.id] ??= { frames: 0, keys: 0, times: [] }; own.epoch = t.epoch; own.keyed = false; } }
    if (value.type === 'stream.tracks.resize.failed') this.refused = value;
  }
  media(data) {
    if (data.length < 28 || data.toString('latin1', 0, 4) !== 'TVT1' || data.readUInt32LE(24) !== data.length - 28) throw Error('not a TVT1 message: ' + data.subarray(0, 28).toString('hex'));
    const kind = data[4]; if (kind === 2) { this.sound++; this.heard?.push([now(), data]); return; } if (kind === 3) { this.cursors++; return; }
    const own = this.tracks[data[6]], epoch = data.readUInt32LE(12); if (!own || !this.layout || data.readUInt32LE(8) !== this.layout.topologyEpoch || epoch !== own.epoch) return;
    own.frames++; this.frames++; this.bytes += data.length; own.times.push(now()); this.times.push(now()); if (data[5] & 1) { own.keys++; own.keyed = true; }
    if (!this.readied && this.layout.tracks.every(t => this.tracks[t.id].keyed)) { this.readied = true; this.send({ type: 'stream.tracks.ready', topologyEpoch: this.layout.topologyEpoch, tracks: this.layout.tracks.map(t => ({ id: t.id, epoch: t.epoch })) }); }
  }
  at(x, y) { const { topologyEpoch, tracks: [first] } = this.layout; return { topologyEpoch, ...(x === undefined ? {} : { track: first.id, epoch: first.epoch, x, y }) }; }
  counts() { return Object.fromEntries(Object.entries(this.tracks).map(([id, t]) => [id, { frames: t.frames, keys: t.keys }])); }
  // A new key frame on each of them: that is what a viewer needs after a break.
  async both(ms) { const before = this.counts(); return (await until('a key frame on each monitor', ms, () => this.live() && Object.entries(this.tracks).every(([id, t]) => t.keys > (before[id]?.keys ?? 0)))).ms; }
  async sizes(sizes) {
    const layout = this.layout, requestId = 'probe-' + Math.round(now());
    this.send({ type: 'stream.tracks.resize', requestId, topologyEpoch: layout.topologyEpoch, fps: 60, tracks: side(sizes) });
    const told = await until('the new sizes', 30_000, () => { if (this.refused?.requestId === requestId) throw Error('refused: ' + JSON.stringify(this.refused)); return this.live() && this.layout !== layout && sizes.every(([w, h], n) => { const t = this.layout.tracks.find(v => v.id === String(n)); return t?.sourceWidth === w && t.sourceHeight === h; }); });
    await until('both monitors at the new size', 20_000, () => this.live() && this.readied); return { infoMs: told.ms, tracks: this.layout.tracks.map(t => `${t.width}x${t.height}`) };
  }
}
const side = sizes => sizes.map(([width, height], n) => ({ id: String(n), width, height, x: sizes.slice(0, n).reduce((sum, [w]) => sum + w, 0), y: 0 }));
export async function connectBoth(sizes, { hear } = {}) {
  const { id, host: { capabilities } } = await desktop(), began = now();
  const stream = new Tracks(await api(`/api/v1/desktops/${id}/connect`, { mode: 'stream', mediaProtocol: 'tracks-v1', tracks: side(sizes), options: { maxWidth: 3840, maxHeight: 2160, fps: 60, bitrate: 20_000_000, audio: true, monitor: 'all' },
    ...(capabilities.streamProfileTracksProtocol ? { streamProfileTracksProtocol: capabilities.streamProfileTracksProtocol } : {}),
    ...(capabilities.cursorTracksProtocol ? { cursorProtocol: 'cursor-v1', cursorTracksProtocol: capabilities.cursorTracksProtocol } : {}), ...(hear && capabilities.audioCodecTracksProtocol ? { audioCodecProtocol: 'audio-opus-v1' } : {}),
    ...(capabilities.sessionResumeProtocol ? { sessionResumeProtocol: capabilities.sessionResumeProtocol } : {}) }));
  if (hear) stream.heard = []; await stream.open(); await until('pictures of both monitors', 90_000, () => stream.live() && stream.readied); stream.firstPictureMs = Math.round(now() - began); return stream;
}
// `pointer`: the desktop's mouse as the Windows app asks for it. 'lock': its cursor apart from the picture, movement, and the cursor in the
// picture while the mouse is locked; 'hold': the held pointer (pointer-hold-v1) as well.
const mouse = pointer => pointer ? { cursorProtocol: 'cursor-v1', relativeMouseProtocol: 'relative-mouse-v1', cursorComposeProtocol: 'cursor-compose-v1', ...(pointer === 'hold' ? { pointerHoldProtocol: 'pointer-hold-v1' } : {}) } : {};
// `pen`: a pen sent as a pen (pen-input-v1), as the Android app asks for it; `touch`: a finger as a finger. `text`: characters as they are
// (text-input-v1), as the phone's keyboard gives them; `lock`: a stream that goes through Windows' lock (lock-stream-v1).
// `app`: as the apps do it, the media over UDP, lossless tiles and the automatic rate (udp-view.mjs).
// `count`: how many pictures of `keep`. `opus`: the sound as the apps ask for it (audio-opus-v1); `hear`: every piece of sound is kept with when it came (sound.mjs).
export async function connect(width, height, { audio = true, keep, count = 120, pointer, pen, touch, text, lock, opus, hear, app } = {}) {
  const { id, host: { capabilities } } = await desktop(), monitor = capabilities.monitors[0]?.id ?? '0', began = now();
  const stream = new Stream(await api(`/api/v1/desktops/${id}/connect`, { mode: 'stream', options: { maxWidth: 3840, maxHeight: 2160, fps: 60, bitrate: app ? 60_000_000 : 12_000_000, audio, monitor, ...(app && capabilities.bitrateProtocol ? { bitrateMode: 'auto' } : {}) }, ...(app && capabilities.udpMediaProtocol ? { udpMediaProtocol: capabilities.udpMediaProtocol } : {}),
    resizeProtocol: 'epoch-v1', initialViewportProtocol: 'epoch-v1', initialViewport: viewport(width, height), viewportEncoderLimitsProtocol: 'separate-v1', ...mouse(pointer), ...(pen ? { penInputProtocol: 'pen-input-v1' } : {}), ...(touch ? { touchInputProtocol: 'touch-input-v1' } : {}), ...(text ? { textInputProtocol: 'text-input-v1' } : {}), ...(lock ? { lockStreamProtocol: 'lock-stream-v1' } : {}), ...(opus && capabilities.audioCodecProtocol ? { audioCodecProtocol: capabilities.audioCodecProtocol } : {}), ...(capabilities.sessionResumeProtocol ? { sessionResumeProtocol: capabilities.sessionResumeProtocol } : {}) }));
  if (keep) stream.keep(keep, width, height, count); if (hear) stream.heard = []; if (app) stream.app = new AppSide(stream, stream.answer.sessionId);
  await stream.open(); await until('stream.info', 60_000, () => stream.live() && stream.info); await until('the first picture', 20_000, () => stream.live() && stream.frames);
  stream.firstPictureMs = Math.round(now() - began); return stream;
}
