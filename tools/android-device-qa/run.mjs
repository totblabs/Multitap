// Drives the Android app on a running emulator the way a person does (adb only: taps, typing, the Home key),
// against host.mjs, and looks at what is really on the screen.
//   node run.mjs <app.apk> <output folder> [--only=step,step]
// Every step is written to result.json as passed or failed with a screenshot; nothing is tried again to pass.
import { execFileSync, spawn, spawnSync } from 'node:child_process';
import { mkdirSync, openSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const [apk, out, ...rest] = process.argv.slice(2), app = 'me.totb.multitap_client', control = 'http://127.0.0.1:8081';
const only = rest.find(a => a.startsWith('--only='))?.slice(7).split(',');
mkdirSync(out, { recursive: true });
const sleep = ms => new Promise(r => setTimeout(r, ms)), began = Date.now();
const say = (...a) => console.log(((Date.now() - began) / 1000).toFixed(1).padStart(6), ...a);
const adb = (...a) => execFileSync('adb', a, { maxBuffer: 64 << 20, timeout: 120_000 });
const sh = (...a) => adb('shell', ...a).toString();
const state = async () => (await fetch(control + '/state')).json();
const act = async name => { const r = await fetch(control + '/do/' + name, { method: 'POST' }); if (!r.ok) throw Error('control ' + name); };
async function until(what, ms, test) {
  const from = Date.now(); let last;
  while (Date.now() - from < ms) { last = await test(); if (last) return { value: last, ms: Date.now() - from }; await sleep(150); }
  throw Error(`${what}: not within ${ms} ms`);
}

// What the accessibility tree says is on the screen. A screen that never rests (a running stream) cannot be read this way.
const plain = s => s.replace(/&#10;/g, ' ').replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&amp;/g, '&').replace(/[\u2060\u200b]/g, '');
function nodes() {
  const r = spawnSync('adb', ['exec-out', 'uiautomator', 'dump', '/dev/tty'], { maxBuffer: 32 << 20, timeout: 30_000 });
  const xml = r.stdout?.toString('utf8') ?? '';
  return [...xml.matchAll(/<node ([^>]*?)\/?>/g)].map(([, a]) => {
    const at = Object.fromEntries([...a.matchAll(/([\w-]+)="([^"]*)"/g)].map(m => [m[1], plain(m[2])]));
    const b = at.bounds?.match(/-?\d+/g)?.map(Number) ?? [0, 0, 0, 0];
    return { label: [at.text, at['content-desc'], at.hint].filter(Boolean).join(' | '), kind: at.class, enabled: at.enabled === 'true', x: (b[0] + b[2]) >> 1, y: (b[1] + b[3]) >> 1, w: b[2] - b[0], h: b[3] - b[1] };
  }).filter(n => n.w > 0 && n.h > 0);
}
const see = (what, ms = 20_000) => until(`"${what}" on the screen`, ms, () => nodes().filter(n => n.enabled && what.test(n.label)).sort((a, b) => a.w * a.h - b.w * b.h)[0]);
const tap = (x, y) => sh('input', 'tap', String(x), String(y));
async function press(what, ms) { const { value: n } = await see(what, ms); tap(n.x, n.y); return n; }
// A text field has no name in the dump before Android 15 (its name is a hint there): the nth one from the top.
async function type(nth, text) {
  const { value: n } = await until(`text field ${nth + 1}`, 20_000, () => nodes().filter(v => v.enabled && v.kind === 'android.widget.EditText').sort((a, b) => a.y - b.y)[nth]);
  tap(n.x, n.y); await sleep(900);
  sh('input', 'text', text.replace(/[&|;<>()$`\\"' ]/g, c => (c === ' ' ? '%s' : '\\' + c)));
}
const keyboardShown = () => /mInputShown=true/.test(sh('dumpsys', 'input_method'));
async function closeKeyboard() { if (keyboardShown()) { sh('input', 'keyevent', '4'); await sleep(700); } }

// The screen itself, as raw pixels.
function pixels() {
  const raw = adb('exec-out', 'screencap'), w = raw.readUInt32LE(0), h = raw.readUInt32LE(4), head = raw.length - w * h * 4;
  if (head < 12 || head > 16) throw Error(`screencap ${w}x${h} with ${raw.length} bytes`);
  return { w, h, at: (x, y) => { const o = head + (y * w + x) * 4; return [raw[o], raw[o + 1], raw[o + 2]]; } };
}
const colour = ([r, g, b]) => (r > 150 && g < 80 && b < 80 ? 'red' : g > 120 && r < 80 && b < 110 ? 'green' : b > 150 && r < 80 && g < 110 ? 'blue' : r > 170 && g > 150 && b < 90 ? 'yellow' : r > 225 && g > 225 && b > 225 ? 'white' : '');
// The test clip: red, green / blue, yellow quarters. Where they are and where the walking white square is.
function picture() {
  const s = pixels(), box = {}, step = 4; let square = null;
  for (let y = 0; y < s.h; y += step) for (let x = 0; x < s.w; x += step) {
    const c = colour(s.at(x, y)); if (!c) continue;
    const b = (box[c] ??= { x0: x, y0: y, x1: x, y1: y, n: 0 });
    b.x0 = Math.min(b.x0, x); b.x1 = Math.max(b.x1, x); b.y0 = Math.min(b.y0, y); b.y1 = Math.max(b.y1, y); b.n++;
  }
  const { red, green, blue, yellow, white } = box;
  if (!red || !green || !blue || !yellow) return null;
  const width = green.x1 - red.x0, height = blue.y1 - red.y0;
  const good = red.x1 <= green.x0 + step && blue.x1 <= yellow.x0 + step && red.y1 <= blue.y0 + step && green.y1 <= yellow.y0 + step;
  if (white) square = Math.round(((white.x0 + white.x1) / 2 - red.x0) * 1280 / width);
  return good ? { x: red.x0, y: red.y0, width, height, aspect: +(width / height).toFixed(2), square, screen: [s.w, s.h] } : null;
}
async function moving(what, ms) {
  const first = await until(what + ': the picture', ms, picture);
  const next = await until(what + ': the picture moves', 5000, () => { const p = picture(); return p && p.square !== first.value.square ? p : null; });
  return { ms: first.ms, ...first.value, movedTo: next.value.square };
}
const front = () => /mCurrentFocus=.*me\.totb\.multitap_client/.test(sh('dumpsys', 'window')) ;
const running = () => { try { return sh('pidof', app).trim(); } catch { return ''; } };
const start = () => sh('am', 'start', '-W', '-n', app + '/.MainActivity').match(/TotalTime: (\d+)/)?.[1];

async function signIn() { await type(0, 'probe'); await closeKeyboard(); await type(1, 'Probe-desk-1280'); await closeKeyboard(); await press(/^Sign in$/); }
async function connect() {
  const before = await state();
  await press(/^Connect\b/, 30_000); await see(/^Connect to Probe desktop/); 
  const buttons = nodes().filter(n => n.enabled && /^Connect$/.test(n.label)); const b = buttons.at(-1); if (!b) throw Error('no Connect button in the question'); tap(b.x, b.y);
  await until('session.start at the Host', 20_000, async () => (await state()).starts > before.starts);
  return moving('connect', 20_000);
}

// The path of the video's datagrams (UDP port 8082) on this machine only; everything else stays untouched.
const root = (...a) => execFileSync('sudo', ['-n', ...a], { stdio: ['ignore', 'pipe', 'pipe'] });
let shaped = false;
function path(...netem) {
  if (!shaped) {
    root('tc', 'qdisc', 'add', 'dev', 'lo', 'root', 'handle', '1:', 'prio', 'bands', '4', 'priomap', ...Array(16).fill('0'));
    root('tc', 'qdisc', 'add', 'dev', 'lo', 'parent', '1:4', 'handle', '40:', 'netem', 'limit', '10000', ...netem);
    for (const side of ['dport', 'sport']) root('tc', 'filter', 'add', 'dev', 'lo', 'parent', '1:0', 'protocol', 'ip', 'prio', '1', 'u32', 'match', 'ip', 'protocol', '17', '0xff', 'match', 'ip', side, '8082', '0xffff', 'flowid', '1:4');
    shaped = true;
  } else root('tc', 'qdisc', 'replace', 'dev', 'lo', 'parent', '1:4', 'handle', '40:', 'netem', 'limit', '10000', ...netem);
}
// How long the picture stood still at a time while something is done to the path.
async function watch(ms) {
  const end = Date.now() + ms; let last = null, since = Date.now(), longest = 0, looks = 0, changes = 0;
  while (Date.now() < end) { const p = picture(); looks++; if (p && p.square !== last) { longest = Math.max(longest, Date.now() - since); since = Date.now(); last = p.square; changes++; } }
  return { looks, changes, longestStillMs: Math.max(longest, Date.now() - since) };
}

const steps = {
  async install() { adb('install', '-r', apk); try { sh('pm', 'grant', app, 'android.permission.POST_NOTIFICATIONS'); } catch { /* before Android 13 */ } return sh('dumpsys', 'package', app).match(/versionName=(\S+)/)?.[1]; },
  async open() { const ms = start(); await see(/Server setup needed/, 40_000); return { startMs: Number(ms) }; },
  async server() {
    await press(/Server setup needed/); await type(0, 'http://10.0.2.2:8080'); await closeKeyboard();
    await press(/^Test connection$/); await press(/^Use HTTP for this address$/); const { value } = await see(/Connection OK/); await press(/^Save$/); return value.label;
  },
  async signIn() { await signIn(); const { ms } = await see(/Probe desktop/, 30_000); return { listMs: ms }; },
  connect,
  async touch() {
    const p = picture(), before = await state(); if (!p) throw Error('no picture'); tap(p.x + p.width * 3 / 4, p.y + p.height / 4);
    const { ms } = await until('a click at the Host', 5000, async () => ((await state()).inputs.button ?? 0) > (before.inputs.button ?? 0)); return { ms, taps: (await state()).taps.slice(-3) };
  },
  async udp() { const { ms } = await until('video on UDP', 15_000, async () => { const s = await state(); return s.path === 'udp' && s.udp.feedbacks > 5; }); return { ms, ...await moving('on UDP', 5000), udp: (await state()).udp }; },
  async loss() {
    const before = (await state()).udp; path('loss', '2%', 'delay', '4ms', '1ms'); const seen = await watch(15_000); path('delay', '0ms'); const after = (await state()).udp;
    const used = Object.fromEntries(['messages', 'datagrams', 'nacks', 'repairs', 'keyframes'].map(k => [k, after[k] - before[k]])); if (!used.nacks) throw Error('nothing was asked again: ' + JSON.stringify(used));
    if (seen.longestStillMs > 2500) throw Error('the picture stood still: ' + JSON.stringify(seen)); return { ...seen, ...used };
  },
  async blackout() { path('loss', '100%'); await sleep(2500); path('delay', '0ms'); const at = Date.now(); const p = await moving('after a blackout of 2.5 s', 10_000); return { ...p, backAfterMs: Date.now() - at, udp: (await state()).udp }; },
  async home() {
    sh('input', 'keyevent', '3'); await sleep(10_000); const away = await state(); start(); const p = await moving('back from Home', 15_000);
    return { ...p, attachedWhileAway: away.attached, startsWhileAway: away.starts };
  },
  async long() { sh('input', 'keyevent', '3'); await sleep(75_000); const away = await state(); start(); const p = await moving('back after 75 s', 25_000); return { ...p, attachedWhileAway: away.attached }; },
  async rotate() {
    sh('settings', 'put', 'system', 'accelerometer_rotation', '0'); const seen = [];
    for (const r of ['1', '0']) { sh('settings', 'put', 'system', 'user_rotation', r); await sleep(1500); seen.push(await moving('rotation ' + r, 10_000)); }
    return seen;
  },
  async screenOff() { sh('input', 'keyevent', '223'); await sleep(8000); sh('input', 'keyevent', '224'); await sleep(500); sh('wm', 'dismiss-keyguard'); return moving('screen on again', 15_000); },
  async cut() { await act('cut'); await sleep(300); return moving('after a cut', 15_000); },
  async outage() { await act('refuse'); await act('cut'); await sleep(6000); await act('accept'); return moving('after 6 s without a server', 25_000); },
  async crash() {
    sh('am', 'crash', app); await until('the app to end', 10_000, () => !running()); await sleep(1500); start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000);
    const { value } = await until('the reason of the earlier end', 30_000, async () => (await (await fetch(control + '/events')).json()).find(e => e.event === 'appStarted' && e.values?.endReason !== undefined)); return value.values;
  },
  async again() { return connect(); },
};

const result = []; let stopped = false;
// The system's log goes to a file as it comes: it is there even when the emulator itself ends.
sh('logcat', '-c'); const logFile = join(out, 'logcat.txt'), logcat = spawn('adb', ['logcat'], { stdio: ['ignore', openSync(logFile, 'w'), 'ignore'] });
const device = { api: sh('getprop', 'ro.build.version.sdk').trim(), release: sh('getprop', 'ro.build.version.release').trim(), model: sh('getprop', 'ro.product.model').trim(), gpu: process.env.GPU };
const alive = () => spawnSync('adb', ['get-state'], { timeout: 10_000 }).stdout?.toString().trim() === 'device';
for (const [name, run] of Object.entries(steps)) {
  if (only && !only.includes(name)) continue;
  const at = Date.now(), row = { name }; result.push(row);
  if (stopped) { row.skipped = stopped; continue; }
  try { row.value = await run(); row.ok = true; } catch (e) { row.ok = false; row.error = String(e.message ?? e).slice(0, 600); try { row.labels = nodes().map(n => n.label).filter(Boolean).slice(0, 40); row.front = front(); row.running = !!running(); } catch { /* no answer */ } }
  row.ms = Date.now() - at;
  if (!row.ok && !alive()) { row.error = 'the emulator itself ended (not the app): ' + row.error; stopped = 'the emulator ended'; }
  try { writeFileSync(join(out, `${String(result.length).padStart(2, '0')}-${name}.png`), adb('exec-out', 'screencap', '-p')); } catch { /* the step says what went wrong */ }
  say(row.ok ? 'PASS' : 'FAIL', name, JSON.stringify(row.value ?? row.error)); if (!row.ok && row.labels) say('     on the screen:', JSON.stringify(row.labels));
  if (!row.ok && ['install', 'open', 'server', 'signIn', 'connect'].includes(name)) stopped = `${name} failed`;
}
logcat.kill(); const log = readFileSync(logFile, 'utf8');
const crashes = [...log.matchAll(/^.*(FATAL EXCEPTION|ANR in me\.totb|Fatal signal|E\/flutter|E flutter).*$/gm)].map(m => m[0].slice(0, 300));
const summary = { device, steps: result, crashes, host: await state().catch(() => null) };
writeFileSync(join(out, 'result.json'), JSON.stringify(summary, null, 1));
try { writeFileSync(join(out, 'events.json'), JSON.stringify(await (await fetch(control + '/events')).json(), null, 1)); } catch { /* the Host is gone */ }
say('crash lines', crashes.length, crashes.slice(0, 5).join('\n'));
process.exit(result.every(r => r.ok) ? 0 : 1);
