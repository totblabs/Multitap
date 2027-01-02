// The whole way at once, as a person with a tablet has it: a real keyboard, mouse and pen (Android's own simulated ones) at the released Android app
// in Android's emulator, this repository's server, the released Host at a real Windows desktop, and there two games of other makers and Edge.
// The verdicts are the games' own words: Doom's demo file (what it understood, 35 times a second), a mod in Luanti that writes down keys, place and
// look, and the page in Edge.
//   node chain.mjs <origin> <control> <out folder> <app.apk> <games.json> <key-eater.apk>      CHAIN_STEPS=lines,doom,luanti,pen: only these of its steps
import { execFile, execFileSync, spawn, spawnSync } from 'node:child_process';
import { createServer } from 'node:http';
import { copyFileSync, createWriteStream, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const [origin, control, out, apk, gamesFile, eaterApk] = process.argv.slice(2), app = 'me.totb.multitap_client', games = JSON.parse(readFileSync(gamesFile, 'utf8').replace(/^\uFEFF/, ''));
mkdirSync(out, { recursive: true });
const sleep = ms => new Promise(r => setTimeout(r, ms)), began = Date.now(), steps = [];
const adb = (...a) => execFileSync('adb', a, { maxBuffer: 64 << 20, timeout: 120_000, windowsHide: true }), sh = (...a) => adb('shell', ...a).toString();
const state = async () => (await fetch(control + '/state')).json();
async function until(what, ms, test) { const from = Date.now(); let last; while (Date.now() - from < ms) { last = await test(); if (last) return { value: last, ms: Date.now() - from }; await sleep(150); } throw Error(`${what}: not within ${ms} ms`); }
const shell = async text => (await promisify(execFile)('powershell.exe', ['-NoProfile', '-Command', text], { windowsHide: true, timeout: 40_000 })).stdout.trim();
const phoneShot = name => { try { writeFileSync(join(out, name + '-phone.png'), adb('exec-out', 'screencap', '-p')); } catch { /* the step says what went wrong */ } };
const deskShot = name => shell(`Add-Type -AssemblyName System.Drawing; Add-Type -Name M -Namespace N -MemberDefinition '[DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); [DllImport("user32.dll")] public static extern int GetSystemMetrics(int n);'; [void][N.M]::SetProcessDPIAware(); $w=[N.M]::GetSystemMetrics(0); $h=[N.M]::GetSystemMetrics(1); $i=New-Object Drawing.Bitmap $w,$h; $g=[Drawing.Graphics]::FromImage($i); $g.CopyFromScreen(0,0,0,0,$i.Size); $i.Save('${join(out, name + '-desktop.png').replaceAll('\\', '/')}'); "$w x $h"`).catch(e => String(e.message).slice(0, 200));
async function step(name, run) {
  const row = { name }, at = Date.now(); steps.push(row); try { row.value = await run(); row.ok = true; } catch (e) { row.ok = false; row.error = String(e.message ?? e).slice(0, 3000); }
  // The emulator ends by itself in some runs (0xc0000005 in code it made): then nothing of this is the app's doing.
  if (!row.ok) { const ended = join(out, '..', 'android', 'emulator-ended.txt'); if (existsSync(ended)) row.error = `the emulator itself ended (not the app) ${readFileSync(ended, 'utf8').trim()}: ${row.error}`; }
  row.ms = Date.now() - at; console.log(`${((Date.now() - began) / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  if (!row.ok) { try { writeFileSync(join(out, 'app-events.json'), JSON.stringify(await (await fetch(control + '/events')).json(), null, 1)); } catch { /* the server is gone */ } phoneShot('failed-' + name); await deskShot('failed-' + name); } writeFileSync(join(out, 'chain.json'), JSON.stringify({ steps }, null, 1)); return row.ok;
}
const good = (value, tests) => { const failed = Object.entries(tests).filter(([, ok]) => !ok).map(([n]) => n); if (failed.length) throw Error(JSON.stringify({ failed, ...value })); return value; };

// What is on the phone's screen, as in ../android-device-qa/run.mjs.
const plain = s => s.replace(/&#10;/g, ' ').replace(/&quot;/g, '"').replace(/&apos;/g, "'").replace(/&lt;/g, '<').replace(/&gt;/g, '>').replace(/&amp;/g, '&').replace(/[\u2060\u200b]/g, '');
function nodes() {
  const xml = spawnSync('adb', ['exec-out', 'uiautomator', 'dump', '/dev/tty'], { maxBuffer: 32 << 20, timeout: 30_000, windowsHide: true }).stdout?.toString('utf8') ?? '';
  return [...xml.matchAll(/<node ([^>]*?)\/?>/g)].map(([, a]) => { const at = Object.fromEntries([...a.matchAll(/([\w-]+)="([^"]*)"/g)].map(m => [m[1], plain(m[2])])), b = at.bounds?.match(/-?\d+/g)?.map(Number) ?? [0, 0, 0, 0];
    return { label: [at.text, at['content-desc'], at.hint].filter(Boolean).join(' | '), kind: at.class, text: at.text, enabled: at.enabled === 'true', x: (b[0] + b[2]) >> 1, y: (b[1] + b[3]) >> 1, w: b[2] - b[0], h: b[3] - b[1] }; }).filter(n => n.w > 0 && n.h > 0);
}
const see = (what, ms = 150_000) => until(`"${what}" on the phone`, ms, () => nodes().filter(n => n.enabled && what.test(n.label)).sort((a, b) => a.w * a.h - b.w * b.h)[0]).catch(e => { throw Error(`${e.message}; there is: ${nodes().map(n => n.label).filter(Boolean).slice(0, 30).join(' / ')}`); });
const tap = (x, y) => sh('input', 'tap', String(x), String(y)), press = async (what, ms) => { const { value: n } = await see(what, ms); tap(n.x, n.y); return n; };
// The keyboard on the glass comes late on a busy machine: it is waited for, taken away, and its going is waited for.
const shown = () => /mInputShown=true/.test(sh('dumpsys', 'input_method'));
const closeKeyboard = async () => { await until('the keyboard on the glass', 5000, shown).catch(() => {}); for (let tries = 1; shown(); tries++) { sh('input', 'keyevent', '4'); if (await until('the keyboard gone', 8000, () => !shown()).catch(e => { if (tries > 3) throw e; return null; })) break; } await sleep(900); };
async function type(nth, text) {
  const { value: n } = await until(`text field ${nth + 1}`, 150_000, () => nodes().filter(v => v.enabled && v.kind === 'android.widget.EditText').sort((a, b) => a.y - b.y)[nth]); if (n.text) throw Error(`field ${nth + 1} is not empty`);
  tap(n.x, n.y); await until('the keyboard on the glass', 15_000, shown); await sleep(500); sh('am', 'broadcast', '-a', 'me.totb.keyeater.TYPE', '--es', 'text', text);
}
const fill = async (nth, text) => { await type(nth, text); await sleep(700); await closeKeyboard(); };
// A device at the phone, through Android's own `uinput`; the waits between its reports are the phone's.
const api = Number(sh('getprop', 'ro.build.version.sdk').trim()); let product = 0;
async function plug(name, keys, { rel = [], abs = {}, props = [] } = {}) {
  const on = spawn('adb', ['shell', 'uinput', '-'], { stdio: ['pipe', 'ignore', 'pipe'], windowsHide: true }), put = o => on.stdin.write(JSON.stringify({ id: 1, ...o }) + '\n'); let said = ''; on.stderr.on('data', d => { said += d; }); on.stdin.on('error', () => {});
  const axes = Object.entries(abs).map(([code, [maximum]]) => ({ code: Number(code), info: { value: 0, minimum: 0, maximum, fuzz: 0, flat: 0, resolution: 0 } }));
  const bits = [[100, [1, ...(rel.length ? [2] : []), ...(axes.length ? [3] : [])]], [101, keys], [102, rel], [103, axes.map(a => a.code)], [110, props]];
  put({ command: 'register', name, vid: 0x18d1, pid: 0xabc0 + product++, bus: 'usb', configuration: bits.filter(([, data]) => data.length).map(([type, data]) => ({ type, data })), abs_info: axes });
  await until(name + ' at Android', 20_000, () => sh('dumpsys', 'input').includes(name)).catch(e => { throw Error(e.message + ': ' + said.slice(0, 300)); }); await sleep(1000);
  return {
    async send(...list) { let ms = 0; if (api >= 35) put({ command: 'updateTimeBase' }); for (const s of list) { const report = Array.isArray(s), wait = report ? 10 : s; if (report) put({ command: 'inject', events: [...s, 0, 0, 0] }); put({ command: 'delay', duration: wait }); ms += wait; } await sleep(ms); },
    async quick(gap, ...reports) { if (api >= 35) put({ command: 'updateTimeBase' }); for (const r of reports) { put({ command: 'inject', events: [...r, 0, 0, 0] }); put({ command: 'delay', duration: gap }); } await sleep(gap * reports.length + 100); },
  };
}
const K = { esc: 1, 1: 2, 2: 3, 3: 4, 4: 5, q: 16, w: 17, e: 18, i: 23, ctrl: 29, a: 30, s: 31, d: 32, l: 38, shift: 42, c: 46, space: 57, f11: 87, end: 107, home: 102 }, B = { left: 272, right: 273 };
const down = n => [1, K[n], 1], up = n => [1, K[n], 0], hit = (n, ms = 60) => [down(n), ms, up(n), 120];
// The same keys as Windows names them.
const VK = { esc: 27, 1: 49, 2: 50, 3: 51, 4: 52, q: 81, w: 87, e: 69, i: 73, ctrl: 17, a: 65, s: 83, d: 68, l: 76, shift: 16, c: 67, space: 32, f11: 122, end: 35, home: 36 };
let board, mouse, pen, W, H, spy, glassLog, hand = ''; const spied = resolve(out, 'windows-got.txt');

adb('logcat', '-G', '16M'); const log = createWriteStream(join(out, 'logcat.txt'));
// Android's input reader could not keep up and threw movement away before any app saw it: the machine, not what is tested here. The log may break off on such a machine: it is taken up again.
let overrun = 0, logs = 0, logcat; const listen = () => { logcat = spawn('adb', ['logcat', '-b', 'main,system,crash,events', '-T', '1'], { stdio: ['ignore', 'pipe', 'ignore'], windowsHide: true }); logcat.stdout.on('data', d => { log.write(d); overrun += d.toString().split('event buffer overrun').length - 1; }); logcat.on('exit', () => { if (logs >= 0 && logs++ < 60) setTimeout(listen, 1000); }); }; listen();
const ready = await step('the app at the server', async () => {
  adb('reverse', 'tcp:' + new URL(origin).port, 'tcp:' + new URL(origin).port); adb('install', '-r', apk); try { sh('pm', 'grant', app, 'android.permission.POST_NOTIFICATIONS'); } catch { /* before Android 13 */ }
  // The usual keyboard app of a fresh Android ends and starts anew while Google's programs bring themselves up to date: the test's own from here on.
  adb('install', '-r', eaterApk); const eater = 'me.totb.keyeater/.KeyEater';
  await until('the keyboard app at Android', 180_000, () => sh('ime', 'list', '-a', '-s').includes(eater)); sh('ime', 'enable', eater); await until('the keyboard app in use', 60_000, () => { try { sh('ime', 'set', eater); } catch { return false; } return sh('settings', 'get', 'secure', 'default_input_method').trim() === eater; }); await sleep(1500);
  sh('am', 'start', '-W', '-n', app + '/.MainActivity'); let taps = 0; for (; ;) { await press(/Server setup needed/, 150_000); taps++; if (await until('the window for the address', 10_000, () => nodes().some(v => v.enabled && v.kind === 'android.widget.EditText')).catch(e => { if (taps > 3) throw e; return null; })) break; } await fill(0, origin); await press(/^Test connection$/); await press(/^Use HTTP for this address$/); await see(/Connection OK/); await press(/^Save$/);
  await fill(0, 'probe'); await fill(1, 'Probe-desk-1280'); await press(/^Sign in$/); await see(/Probe desktop/);
  return { taps, app: sh('dumpsys', 'package', app).match(/versionName=(\S+)/)?.[1], android: sh('getprop', 'ro.build.version.release').trim(), host: (await state()).host.version };
}) && await step('keyboard, mouse and pen', async () => {
  board = await plug('Multitap keyboard', Array.from({ length: 248 }, (_, i) => i + 1)); mouse = await plug('Multitap mouse', [272, 273, 274, 275, 276], { rel: [0, 1, 6, 8] });
  glassLog = spawn('adb', ['shell', '-t', '-t', 'getevent', '-t'], { stdio: ['ignore', 'pipe', 'ignore'], windowsHide: true }); glassLog.stdout.on('data', d => { hand += d; });
  return { keyboardApp: sh('settings', 'get', 'secure', 'default_input_method').trim(), screen: sh('wm', 'size').trim() };
}) && await step('connect', async () => {
  const word = async () => (await state()).host.capabilities?.viewportFailureReason ?? '', said = await word();
  await press(/^Stream$/); await see(/^Connect to Probe desktop/); const { value: b } = await until('the Connect button', 90_000, () => nodes().filter(n => n.enabled && /^Connect$/.test(n.label)).at(-1)); tap(b.x, b.y);
  const { ms } = await until('the stream', 60_000, async () => (await state()).sessions.some(s => s.ready));
  await sleep(3000); if (/ImmersiveModeConfirmation/.test(sh('dumpsys', 'window', 'windows'))) { const { value: note } = await until('the note about full screen', 90_000, () => nodes().find(n => /^got it$/i.test(n.label))); tap(note.x, note.y); await sleep(1000); }
  phoneShot('connected'); const desk = await deskShot('connected'); [W, H] = desk.split(' x ').map(Number); return { ms, desktop: desk, hostSaid: said };
}) && await step('the way of a hand', async () => {
  // What Windows gets, whoever is in front (spy.ps1), and how long a movement of the mouse at the tablet takes to be there: once it stands under 0.4 s
  // three times in a row the machine has caught up with itself and the games can be judged.
  spy = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(dirname(fileURLToPath(import.meta.url)), 'spy.ps1'), '-Out', spied], { stdio: ['ignore', 'ignore', 'inherit'] }); await until('the recorder', 40_000, () => got().length);
  // GitHub's machine tells of its paging file in the middle of the screen, and its own console lies in front: away with both, or the recorder may get nothing (Windows gives raw input only to a program that stands as high as the one in front).
  await shell("Get-Process SystemPropertiesPerformance -ErrorAction SilentlyContinue | Stop-Process -Force; (New-Object -ComObject Shell.Application).MinimizeAll()").catch(() => {}); await sleep(1500);
  const front = () => readFileSync(spied, 'utf8').split('\n').filter(l => l.split(' ')[1] === 'f').map(l => l.trim().split(' ').slice(2).join(' ')); let lost = 0;
  const took = [], end = Date.now() + 120_000; while (took.length < 3 || took.slice(-3).some(ms => ms > 400)) { if (Date.now() > end) throw Error('the machine is too slow: ' + took); const n = got().length, at = Date.now(); void mouse.send([2, 0, 6], 60, [2, 0, -6]); const there = await until('the mouse at Windows', 6000, () => got().length > n).catch(() => { lost++; return null; }); if (!there) { if (lost > 8) throw Error('the mouse does not come to Windows; in front: ' + front().join(', ')); continue; } took.push(there.ms); await sleep(700); }
  return { tookMs: took, lost, front: front() };
});
// Rows of the recorder: a movement, a button or the wheel, or a key; keys that are held repeat, once is enough.
function got() { let t = ''; try { t = readFileSync(spied, 'utf8'); } catch { return []; } return t.split('\n').slice(0, -1).filter(l => l.split(' ')[1] !== 'f').map(l => { const [at, kind, ...v] = l.split(' '), n = v.map(Number); return kind === 'm' ? { at: +at, dx: n[3], dy: n[4], flags: n[0], button: n[1], wheel: n[2] } : { at: +at, key: n[0], down: n[1] === 1, ready: kind === 'ready' }; }); }
// Does something at the tablet and waits until it is all at Windows: nothing new for 0.7 s. What was held there and for how long, and how far the mouse went.
async function sent(run) {
  const streams = await begun(), over0 = overrun, h = hand.length, n = got().length, from = Date.now(); await run(); const over = Date.now() + 15_000; let size = -1; while (Date.now() < over) { const now = got().length; if (now > n && now === size) break; size = now; await sleep(700); } await sleep(400);
  const rows = got().slice(n), held = [], open = {}; for (const r of rows) { const name = r.key ? Object.keys(VK).find(k => VK[k] === r.key) ?? r.key : r.button & 3 ? 'left' : r.button & 12 ? 'right' : ''; if (!name) continue; const on = r.key ? r.down : !!(r.button & 5); if (on) open[name] ??= r.at; else if (open[name]) { held.push([name, r.at - open[name]]); delete open[name]; } }
  // The same keys and buttons as the devices at the phone had them (the kernel's own times).
  const did = [], on = {}; let moved = 0; for (const [, s, type, code, value] of hand.slice(h).matchAll(/\[\s*([\d.]+)\]\s+\S+\s+([0-9a-f]{4}) ([0-9a-f]{4}) ([0-9a-f]{8})/g)) {
    const c = parseInt(code, 16), v = parseInt(value, 16) | 0; if (type === '0002' && c < 2) moved += c === 0 ? v : 0; if (type !== '0001') continue; const name = c === B.left ? 'left' : c === B.right ? 'right' : Object.keys(K).find(k => K[k] === c); if (!name) continue;
    if (v === 1) on[name] ??= +s; else if (v === 0 && on[name]) { did.push([name, Math.round((+s - on[name]) * 1000)]); delete on[name]; } }
  const late = held.length === did.length && held.every(([k], i) => k === did[i][0]) ? held.map(([, ms], i) => ms - did[i][1]) : null;
  if (overrun !== over0) throw Error('the machine was too slow: Android itself dropped input ("event buffer overrun") in this part');
  if (await begun() !== streams) throw Error('the connection was made anew in the middle: nothing can be said of this part');
  return { held, did, late, moved, still: Object.keys(open), x: rows.reduce((s, r) => s + (r.flags & 1 ? 0 : r.dx ?? 0), 0), y: rows.reduce((s, r) => s + (r.flags & 1 ? 0 : r.dy ?? 0), 0), wheel: rows.reduce((s, r) => s + (r.button & 1024 ? r.wheel : 0), 0), places: rows.filter(r => r.flags & 1).length, ms: rows.length ? rows.at(-1).at - from : 0 };
}
const begun = async () => (await state()).sessions.map(s => s.id).join();
const middle = async () => { await mouse.send(...Array(4).fill([2, 0, 2]), 300, [1, B.left, 1], 80, [1, B.left, 0], 300); };

const only = (process.env.CHAIN_STEPS ?? '').split(',').filter(Boolean), asked = name => !only.length || only.includes(name);
if (ready) {
  // A finger beside a line (edge-grab-v1): the line between two panes and the border of the window of a plain program, and a divider in a page of Edge, which
  // passes over the mouse for half a second after a finger's last word. How far each line went is their own word.
  if (asked('lines')) await step('a finger at the lines', async () => {
    const file = resolve(out, 'panes.json'), seen = {}, wrong = [], set = hand.length, here = dirname(fileURLToPath(import.meta.url)); rmSync(file, { force: true });
    const program = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(here, 'panes.ps1'), '-Out', file], { stdio: ['ignore', 'ignore', 'inherit'] });
    const panes = () => { try { return JSON.parse(readFileSync(file, 'utf8')); } catch { return null; } }; let page = null, heard = 0, server, browser;
    try {
      await until('the window with two panes', 60_000, () => panes()?.line); await press(/^Now pointer|^Pointer$/); await see(/^Now touch|^Touch$/); await sleep(800);
      const [gw, gh] = sh('wm', 'size').match(/(\d+)x(\d+)/).slice(1).map(Number), glass = await plug('Multitap glass', [325, 330], { props: [1], abs: { 47: [9], 48: [255], 49: [255], 53: [Math.max(gw, gh) - 1], 54: [Math.min(gw, gh) - 1], 57: [65535], 58: [255] } });
      let id = 0; const on = ([x, y]) => [3, 47, 0, 3, 57, ++id, 3, 48, 40, 3, 49, 40, 3, 58, 60, 3, 53, Math.round(x), 3, 54, Math.round(y), 1, 330, 1, 1, 325, 1], go = ([x, y], n) => [3, 47, 0, 3, 58, 60 + (n & 1), 3, 53, Math.round(x), 3, 54, Math.round(y)], off = [3, 47, 0, 3, 57, -1, 1, 330, 0, 1, 325, 0];
      // Where a place on the glass is there: from two taps, which have to come as a finger's.
      const places = async (name, tapped) => { const g = [[gw * 0.5, gh * 0.4], [gw * 0.66, gh * 0.62]], c = [await tapped(g[0]), await tapped(g[1])]; seen[name] = { g, c }; const sx = (g[1][0] - g[0][0]) / (c[1][0] - c[0][0]), sy = (g[1][1] - g[0][1]) / (c[1][1] - c[0][1]); return (x, y) => [g[0][0] + (x - c[0][0]) * sx, g[0][1] + (y - c[0][1]) * sy]; };
      const tap = at => glass.send(on(at), 60, off, 500);
      // The finger comes down there, rests, goes that far across (4 pixels in 10 ms, or 24 when it is quick), stands there a moment as a real one does, pressing a little more and a little less, and is lifted.
      const drag = (to, x, y, dx, dy = 0, quick = false) => { const n = Math.ceil(Math.hypot(dx, dy) / (quick ? 24 : 4)); return glass.send(on(to(x, y)), 700, ...Array.from({ length: n }, (_, i) => go(to(x + dx * (i + 1) / n, y + dy * (i + 1) / n), i)), ...Array.from({ length: 15 }, (_, i) => go(to(x + dx, y + dy), i)), off, 900); };
      // A slow machine is still at it by then: what it says twice, 400 ms apart.
      const rested = async read => { let was = await read(); for (const over = Date.now() + 8000; Date.now() < over;) { await sleep(400); const is = await read(); if (is === was) break; was = is; } return was; };
      const check = (name, went, wanted) => { (seen[name] ??= []).push(went); if (Math.abs(went - wanted) > 2) wrong.push(`${name}: ${went} of ${wanted}`); };
      const onPanes = await places('panes', async at => { const n = panes().presses; await tap(at); return (await until('the finger at the window', 15_000, () => { const p = panes(); return p && p.presses > n && p; })).value.pressed; });
      if (!seen.panes.c.every(([, , finger]) => finger)) wrong.push('a tap is not a finger');
      let p = panes(); const y = (p.top + p.bottom) >> 1; { const held = glass.send(on(onPanes(p.line + 10, y)), 1000, off, 800); await sleep(450); phoneShot('lines-lit'); await held; } if (panes().line !== p.line) wrong.push('the line moved under a finger that rested');
      for (const [beside, by, quick] of [[8, 60, false], [-6, -60, true], [1, 80, true], [0, -80, false]]) { p = panes(); await drag(onPanes, p.line + 2 + beside, y, by, 0, quick); check('the line between the panes' + (quick ? ', quick' : ''), await rested(() => panes().line) - p.line, by); }
      for (const [beside, by, quick] of [[-7, -50, false], [6, 50, true]]) { p = panes(); await drag(onPanes, p.window[2] + beside, y, by, 0, quick); check("the window's right border" + (quick ? ', quick' : ''), await rested(() => panes().window[2]) - p.window[2], by); }
      // Beside the line but along it: a finger that scrolls, as ever.
      p = panes(); await drag(onPanes, p.line - 9, y + 60, 2, -90); if (await rested(() => panes().line) !== p.line) wrong.push('a swipe along the line moved it'); phoneShot('lines-panes'); program.kill();

      // No word to choose: a finger that rests here as long as a slow machine needs is a long press for Edge, which chooses the nearest word and opens a small menu for it; the menu takes the next finger.
      const html = `<!doctype html><meta charset="utf-8"><title>lines</title><body style="margin:0;height:100vh;overflow:hidden;font:16px sans-serif;background:#fff;user-select:none"><div id="left" style="position:absolute;left:0;top:0;bottom:0;width:300px;background:#eee">left</div><div id="bar" style="position:absolute;left:300px;top:0;bottom:0;width:5px;background:#999;cursor:col-resize;touch-action:none"></div><script>
const bar = document.getElementById('bar'), left = document.getElementById('left'); let at = 300, hold = null, holder = 0, presses = 0, pressed = null, seen = [];
for (const n of ['pointerdown', 'pointerup', 'pointercancel', 'pointermove']) addEventListener(n, e => { if (n !== 'pointermove' || seen.at(-1) !== n + ' ' + e.pointerType) seen.push(n + ' ' + e.pointerType); }, true);
addEventListener('pointerdown', e => { presses++; pressed = [e.clientX, e.clientY, e.pointerType === 'touch' ? 1 : 0]; if (e.target === bar) { hold = e.clientX - at; holder = e.pointerId; bar.setPointerCapture(holder); } });
addEventListener('pointermove', e => { if (hold === null || e.pointerId !== holder) return; at = Math.max(40, Math.round(e.clientX - hold)); bar.style.left = left.style.width = at + 'px'; }); for (const n of ['pointerup', 'pointercancel']) addEventListener(n, e => { if (e.pointerId === holder) hold = null; });
setInterval(() => fetch('/state', { method: 'POST', body: JSON.stringify({ at, holds: hold !== null, presses, pressed, inner: [innerWidth, innerHeight], seen: seen.slice(-12) }) }).catch(() => {}), 50);</script></body>`;
      server = createServer((q, r) => { if (q.method === 'POST') { let t = ''; q.on('data', d => { t += d; }); q.on('end', () => { try { page = JSON.parse(t); heard++; } catch { /* cut off */ } r.end(); }); return; } r.setHeader('content-type', 'text/html'); r.end(html); }).listen(8187, '127.0.0.1');
      browser = spawn(`${process.env['ProgramFiles(x86)']}\\Microsoft\\Edge\\Application\\msedge.exe`, ['--no-first-run', '--no-default-browser-check', '--user-data-dir=' + join(out, '..', 'edge-lines'), '--window-position=20,10', '--window-size=900,420', '--app=http://127.0.0.1:8187/'], { stdio: 'ignore' });
      const now = async () => { const n = heard; await until('the page', 20_000, () => heard > n + 1); return page; }; await until('the page', 60_000, () => page); await sleep(3000);
      const onPage = await places('page', async at => { const n = (await now()).presses; await tap(at); return (await until('the finger at the page', 15_000, async () => { const v = await now(); return v.presses > n && v; })).value.pressed; });
      for (let n = 0; n < 16; n++) {
        const by = n & 1 ? -70 : 70, quick = [0, 3].includes(n & 3), v = await now(); await drag(onPage, v.at + 2 + [9, -7, 0, 2][n >> 2], Math.round(v.inner[1] * 0.45), by, 0, quick); await rested(async () => (await now()).at); const then = await now(), went = then.at - v.at;
        check('the divider in the page' + (quick ? ', quick' : ''), went, by); if (then.holds) wrong.push('the page still holds the divider'); if (Math.abs(went - by) > 2) { (seen.page.lost ??= []).push([n, ...then.seen]); phoneShot('lines-lost-' + n); }
      }
      phoneShot('lines-page'); await press(/^Now touch|^Touch$/); await see(/^Now pointer|^Pointer$/); if (wrong.length) throw Error(JSON.stringify({ wrong, ...seen })); return seen;
    } finally { writeFileSync(join(out, 'lines-hand.txt'), hand.slice(set)); program.kill(); server?.close(); if (browser) { try { execFileSync('taskkill', ['/IM', 'msedge.exe', '/T', '/F'], { stdio: 'ignore' }); } catch { /* it had ended */ } browser.unref(); } }
  });

  if (asked('doom')) await step('Doom', async () => {
    const at = {}, folder = dirname(games.doom), demo = join(folder, 'qa.lmp'); rmSync(demo, { force: true });
    const game = spawn(games.doom, ['-iwad', games.wad, '-config', games.doomConfig, '-extraconfig', games.doomMore, '-warp', '1', '1', '-skill', '1', '-nomonsters', '-nosound', '-longtics', '-record', 'qa'], { cwd: folder, stdio: 'ignore' }); let over = null; game.on('exit', c => { over = c ?? 'killed'; });
    try {
      await sleep(9000); if (over !== null) throw Error('the game ended with ' + over); at.start = await sent(middle); phoneShot('doom-start');
      // Forward, forward running, back, to the left, to the right, forward and to the right at once; E; turn right and left; fire with the mouse
      // and with Ctrl; the fist. Between them half a second of nothing.
      const rest = 500, turn = (dx, n) => Array(n).fill([2, 0, dx]);
      at.keys = await sent(() => board.send(down('w'), 2000, up('w'), rest, down('shift'), 50, down('w'), 1000, up('w'), 50, up('shift'), rest, down('s'), 1000, up('s'), rest, down('a'), 600, up('a'), rest, down('d'), 600, up('d'), rest, down('w'), 200, down('d'), 600, up('d'), 200, up('w'), rest, ...hit('e', 100), rest));
      at.right = await sent(() => mouse.quick(8, ...turn(4, 100))); phoneShot('doom-turned'); at.left = await sent(() => mouse.quick(2, ...turn(-7, 200))); at.fire = await sent(() => mouse.send([1, B.left, 1], 300, [1, B.left, 0], rest)); at.ctrl = await sent(() => board.send(down('ctrl'), 300, up('ctrl'), 1000));
      // As one plays: forward, turning and firing at the same time.
      at.play = await sent(() => Promise.all([board.send(down('w'), 1500, up('w'), rest), (async () => { await sleep(300); await mouse.quick(5, ...turn(3, 100), [1, B.left, 1], ...turn(3, 60), [1, B.left, 0], ...turn(3, 20)); })()]));
      at.end = await sent(() => board.send(...hit('1', 400), 800, ...hit('q', 100), 1500)); writeFileSync(join(out, 'doom-windows.json'), JSON.stringify(at, null, 1)); await until('the demo', 8000, () => existsSync(demo)); await deskShot('doom-end');
    } finally { game.kill(); }
    copyFileSync(demo, join(out, 'doom.lmp')); const b = readFileSync(demo), size = b[0] === 111 ? 5 : 4, tics = [];
    for (let i = 13; i + size <= b.length && b[i] !== 0x80; i += size) tics.push({ forward: b.readInt8(i), side: b.readInt8(i + 1), turn: size === 5 ? b.readInt16LE(i + 2) : b.readInt8(i + 2) * 256, buttons: b[i + size - 1] });
    // Runs of tics in which the same is held, a turn apart from them: what was held for how long.
    const runs = []; for (const t of tics) { const what = [t.forward && `forward ${t.forward}`, t.side && `side ${t.side}`, t.buttons & 128 ? '' : t.buttons & 1 && 'fire', t.buttons & 128 ? '' : t.buttons & 2 && 'use', t.buttons & 128 ? '' : t.buttons & 4 && `weapon ${(t.buttons >> 3 & 7) + 1}`].filter(Boolean).join(', '); const last = runs.at(-1); if (last?.what === what) { last.tics++; last.turn += t.turn; } else runs.push({ what, tics: 1, turn: t.turn }); }
    const told = runs.filter(r => r.what || Math.abs(r.turn) > 0).map(r => `${r.what || 'nothing held'} ${Math.round(r.tics * 1000 / 35)} ms${r.turn ? `, turned ${-r.turn / 8}` : ''}`), first = runs.findIndex(r => r.what === 'forward 25' && r.tics > 40), after = runs.slice(first).filter(r => r.what), ms = n => (after[n]?.tics ?? 0) * 1000 / 35;
    // What was pressed, in its order, and how long the game had it: as long as Windows had it, to two tics (57 ms) and one more for the beginning.
    const [w1, w2, , s1, a1, d1, d2, w3, e1] = at.keys.held.map(([, ms]) => ms), wanted = [['forward 25', w1], ['forward 50', w2], ['forward -25', s1], ['side -24', a1], ['side 24', d1], ['forward 25', null], ['forward 25, side 24', d2], ['forward 25', null], ['use', e1]], near = (a, b) => b === null ? a > 0 : Math.abs(a - b) <= 86; void w3;
    const turned = -tics.reduce((n, t) => n + t.turn, 0) / 8, fires = runs.filter((r, i) => /fire/.test(r.what) && !/fire/.test(runs[i - 1]?.what ?? '')).length;
    return good({ tics: tics.length, told, turned, held: at.keys.held, did: at.keys.did, late: [at.keys, at.fire, at.ctrl, at.play, at.end].map(v => v.late) }, { 'every key and button came to Windows in its order': [at.keys, at.right, at.left, at.fire, at.ctrl, at.end].every(v => v.late && !v.still.length), 'every count of the mouse came to Windows': [at.start, at.right, at.left, at.play].every(v => v.x === v.moved), ...Object.fromEntries(wanted.map(([what, long], n) => [`${n + 1}. ${what} for ${long} ms`, after[n]?.what === what && near(ms(n), long)])), 'turned as far as the mouse went (400 - 1400 + 540)': turned === at.start.x + at.right.x + at.left.x + at.play.x, 'fired four times (the click that gave the game the mouse, the button, Ctrl, the button while running)': fires === 4, 'forward and fire at once': after.some(r => r.what === 'forward 25, fire'), 'the fist': after.some(r => /weapon 1/.test(r.what)) });
  });

  if (asked('luanti')) await step('Luanti', async () => {
    const watch = join(games.world, 'watch.jsonl'); rmSync(watch, { force: true });
    const game = spawn(games.luanti, ['--config', games.luantiConfig, '--world', games.world, '--go', '--name', 'tester', '--logfile', join(out, 'luanti.txt')], { cwd: dirname(games.luanti), stdio: 'ignore' }); let over = null; game.on('exit', c => { over = c ?? 'killed'; });
    const at = {}, rows = () => readFileSync(watch, 'utf8').trim().split('\n').filter(Boolean).map(l => JSON.parse(l)), sum = {};
    try {
      await until('the game', 120_000, () => existsSync(watch) && rows().length > 8 || (over !== null && (() => { throw Error('the game ended with ' + over); })())); await sleep(5000); await sent(middle); await sleep(1000); phoneShot('luanti-start');
      const from = rows().length, part = async (name, run) => { const n = rows().length; at[name] = await sent(run); sum[name] = rows().slice(n - 1); };
      await part('w', () => board.send(down('w'), 2000, up('w'))); await part('jump', () => board.send(...hit('space', 150), 700, ...hit('space', 150), 700)); await part('creep', () => board.send(down('shift'), 100, down('w'), 1000, up('w'), 100, up('shift')));
      await part('side', () => board.send(down('a'), 600, up('a'), 300, down('d'), 600, up('d'))); await part('right', () => mouse.quick(8, ...Array(100).fill([2, 0, 4]))); await part('left', () => mouse.quick(8, ...Array(100).fill([2, 0, -4]))); await part('down', () => mouse.quick(8, ...Array(50).fill([2, 1, 4])));
      phoneShot('luanti-turned'); await part('three', () => board.send(...hit('3', 100))); await part('wheel', () => mouse.send([2, 8, -1], 300, [2, 8, -1], 300)); await part('dig', () => mouse.send([1, B.left, 1], 700, [1, B.left, 0], 200)); await part('place', () => mouse.send([1, B.right, 1], 300, [1, B.right, 0], 200));
      // Its own window with a cursor and back: the mouse has to look around again.
      await part('menu', async () => { await board.send(...hit('i', 100), 1500); await mouse.quick(8, ...Array(50).fill([2, 0, 3])); phoneShot('luanti-window'); await deskShot('luanti-window'); await board.send(...hit('esc', 100), 1500); }); await part('again', () => mouse.quick(8, ...Array(100).fill([2, 0, 4])));
      await part('all', () => Promise.all([board.send(down('w'), 300, down('space'), 1200, up('space'), 200, up('w')), mouse.quick(8, ...Array(150).fill([2, 0, 2]))]));
      sum.lines = rows().length - from; writeFileSync(join(out, 'luanti-windows.json'), JSON.stringify(at, null, 1));
    } finally { game.kill(); await sleep(500); if (existsSync(watch)) copyFileSync(watch, join(out, 'luanti.jsonl')); }
    const span = (part, key) => { let ms = 0, times = 0; const r = sum[part]; r.forEach((v, i) => { const on = v.held.split(' ').includes(key); if (on && !r[i - 1]?.held.split(' ').includes(key)) times++; if (on && r[i + 1]) ms += r[i + 1].at - v.at; }); return [times, ms]; };
    const yaw = part => { const r = sum[part]; let d = r.at(-1).yaw - r[0].yaw; while (d > Math.PI) d -= 2 * Math.PI; while (d < -Math.PI) d += 2 * Math.PI; return +(d * 180 / Math.PI).toFixed(1); }, way = part => +Math.hypot(sum[part].at(-1).x - sum[part][0].x, sum[part].at(-1).z - sum[part][0].z).toFixed(1), high = part => +(Math.max(...sum[part].map(v => v.y)) - sum[part][0].y).toFixed(2), item = part => sum[part].at(-1).item;
    const v = { w: [...span('w', 'up'), way('w')], jump: [...span('jump', 'jump'), high('jump')], creep: [...span('creep', 'sneak'), way('creep')], side: [span('side', 'left'), span('side', 'right')], yaw: { right: yaw('right'), left: yaw('left'), menu: yaw('menu'), again: yaw('again') }, pitch: +((sum.down.at(-1).pitch - sum.down[0].pitch) * 180 / Math.PI).toFixed(1), item: { three: item('three'), wheel: item('wheel') }, dig: span('dig', 'dig'), place: span('place', 'place'), all: { w: span('all', 'up'), jump: span('all', 'jump'), yaw: yaw('all'), way: way('all') } };
    const near = (a, b, off = 250) => Math.abs(a - b) <= off;
    v.late = Object.fromEntries(Object.entries(at).filter(([, a]) => a.late?.length).map(([k, a]) => [k, a.late])); v.x = Object.fromEntries(Object.entries(at).filter(([, a]) => a.moved || a.x).map(([k, a]) => [k, [a.moved, a.x]]));
    return good(v, { 'W for two seconds': v.w[0] === 1 && near(v.w[1], at.w.held[0]?.[1]) && v.w[2] > 4, 'two jumps': v.jump[0] === 2 && v.jump[2] > 0.5, 'creeping': v.creep[0] === 1 && near(v.creep[1], at.creep.held.find(([k]) => k === 'shift')?.[1]) && v.creep[2] > 0.5, 'A and D': v.side.every(([n, ms], i) => n === 1 && near(ms, at.side.held[i]?.[1])), 'every key and button came to Windows in its order': Object.entries(at).every(([k, a]) => k === 'all' || k === 'menu' || a.late && !a.still.length), 'every count of the mouse came to Windows': ['right', 'left', 'all'].every(k => at[k].x === at[k].moved), 'and after its window (the first counts still go by the app\'s own pointer, which runs a little faster: 2 or 3 of 400 more)': at.again.x >= at.again.moved && at.again.x <= at.again.moved + 6, 'looks right and left as far': v.yaw.right < -20 && Math.abs(v.yaw.right + v.yaw.left) < 2, 'looks down': v.pitch > 10, '3': v.item.three === 3, 'the wheel, two on': v.item.wheel === 5,
      'digs': v.dig[0] === 1 && near(v.dig[1], at.dig.held[0]?.[1]), 'places': v.place[0] === 1, 'nothing turns while its window is open': Math.abs(v.yaw.menu) < 1, 'looks around again after it': Math.abs(v.yaw.again - v.yaw.right) < 2, 'runs, jumps and turns at once': v.all.w[0] === 1 && v.all.jump[0] === 1 && v.all.yaw < -10 && v.all.way > 3 });
  });

  if (asked('pen')) await step('the pen in Edge', async () => {
    const link = 230, html = `<!doctype html><meta charset="utf-8"><title>page</title><body style="margin:0;font:22px sans-serif;white-space:nowrap;padding-top:${link}px">${Array.from({ length: 200 }, (_, n) => `<p>line ${n} the quick brown fox jumps over the lazy dog and runs away over the hills and far away again and again</p>`).join('')}<script>
const seen = []; let last = null; for (const n of ['pointerdown', 'pointerup', 'pointercancel', 'contextmenu', 'keydown']) addEventListener(n, e => seen.push(n + ' ' + (e.pointerType ?? e.code ?? '') + ' ' + (e.button ?? e.key)), true); addEventListener('pointermove', e => { last = [e.clientX, e.clientY, e.pointerType]; }, true);
setInterval(() => fetch('/state', { method: 'POST', body: JSON.stringify({ selected: String(getSelection()).length, y: Math.round(scrollY), inner: [innerWidth, innerHeight], ratio: devicePixelRatio, focus: document.hasFocus(), last, seen: seen.slice(-14), events: seen.length }) }).catch(() => {}), 60);</script></body>`;
    let page = null, heard = 0; const server = createServer((q, r) => { if (q.method === 'POST') { let t = ''; q.on('data', d => { t += d; }); q.on('end', () => { try { page = JSON.parse(t); heard++; } catch { /* cut off */ } r.end(); }); return; } r.setHeader('content-type', 'text/html'); r.end(html); }).listen(8186, '127.0.0.1');
    const now = async () => { const n = heard; await until('the page', 15_000, () => heard > n + 1); return page; }, edge = `${process.env['ProgramFiles(x86)']}\\Microsoft\\Edge\\Application\\msedge.exe`, seen = {}, wrong = [];
    const browser = spawn(edge, ['--no-first-run', '--no-default-browser-check', '--user-data-dir=' + join(out, '..', 'edge-profile'), '--new-window', 'http://127.0.0.1:8186/'], { stdio: 'ignore' });
    try {
      await until('the page', 60_000, () => page); await sleep(3000); await middle(); await board.send(...hit('f11'), 2500);
      // The pen on the phone's glass, and where the page sees it: from two places comes the way from the desktop's pixels to the glass.
      const [gw, gh] = sh('wm', 'size').match(/(\d+)x(\d+)/).slice(1).map(Number), wide = gw > gh ? [gw, gh] : [gh, gw]; pen = await plug('Multitap pen', [320, 330, 331], { props: [1], abs: { 0: [wide[0] - 1], 1: [wide[1] - 1], 24: [4095], 26: [180], 27: [180] } });
      const at = (x, y) => [3, 0, Math.round(x), 3, 1, Math.round(y)], look = async (x, y) => { const was = String((await now()).last); await pen.send([1, 320, 1, ...at(x, y), 3, 26, 90, 3, 27, 90], 80, at(x + 1, y), 80, at(x, y), 400); const { value: { last } } = await until('the pen at the page', 15_000, async () => { const v = await now(); return v.last && String(v.last) !== was && v; }); await sleep(500); await pen.send([1, 320, 0], 700); return page.last ?? last; };
      const p = [[wide[0] * 0.3, wide[1] * 0.4], [wide[0] * 0.7, wide[1] * 0.8]], c = [await look(...p[0]), await look(...p[1])]; seen.places = { glass: wide, p, c }; if (!c[0] || !c[1] || c[1][0] - c[0][0] < 100) throw Error('the page does not see the pen: ' + JSON.stringify(seen.places));
      const sx = (p[1][0] - p[0][0]) / (c[1][0] - c[0][0]), sy = (p[1][1] - p[0][1]) / (c[1][1] - c[0][1]), glass = (x, y) => at(p[0][0] + (x - c[0][0]) * sx, p[0][1] + (y - c[0][1]) * sy), { inner: [w, h], ratio } = await now();
      const stroke = async (x0, y0, x1, y1, button, n = 24) => { await pen.send([1, 320, 1, ...glass(x0, y0), 3, 26, 90, 3, 27, 90], 60, glass(x0 + 1, y0), 60, ...(button ? [[1, 331, 1], 60] : []), [1, 330, 1, 3, 24, 2000], 20, ...Array.from({ length: n }, (_, i) => glass(x0 + (x1 - x0) * (i + 1) / n, y0 + (y1 - y0) * (i + 1) / n)), 60, [1, 330, 0, 3, 24, 0], 60, ...(button ? [[1, 331, 0], 40] : []), [1, 320, 0], 1400); };
      const quiet = async () => { let n = -1; for (const over = Date.now() + 10_000; Date.now() < over;) { const { events, y: top, selected } = await now(), word = [events, top, selected].join(); if (word === n) return; n = word; await sleep(500); } };
      const begin = async () => { await board.send(...hit('esc'), ...hit('home'), 500); await mouse.send([1, B.left, 1], 60, [1, B.left, 0], 700); const v = await now(); if (v.selected || v.y) throw Error('not at the beginning: ' + JSON.stringify(v)); return v; };
      const check = async (name, run, test) => { const was = await begin(); await run(); await quiet(); const v = await now(), got = { selected: v.selected, y: v.y, heard: v.events > was.events ? v.seen.slice(-(v.events - was.events)) : [] }; seen[name] = got; if (!test(got)) wrong.push(name); }, y = Math.round(h * 0.5), menu = g => g.heard.some(s => s.startsWith('contextmenu'));
      await check('drag right with the button', () => stroke(200, y, 700, y, true), g => g.selected > 8 && !menu(g) && !g.y); writeFileSync(join(out, 'input-after-first-drag.txt'), sh('dumpsys', 'input')); phoneShot('edge-selected');
      await check('drag left with the button', () => stroke(700, y, 200, y, true), g => g.selected > 8 && !menu(g) && !g.y); await check('drag down with the button', () => stroke(200, y - 80, 300, y + 120, true), g => g.selected > 100 && !menu(g) && !g.y);
      await check('thirty short drags', async () => { let n = 0; for (let i = 0; i < 30; i++) { await begin(); await stroke(200, y, 340, y, true, 8); await quiet(); const v = await now(); if (v.selected > 4 && v.selected < 40) n++; } seen.short = n; }, () => seen.short === 30);
      await check('a tap with the button', async () => { await stroke(400, y, 401, y, true, 1); }, menu); await board.send(...hit('esc'), 500); await check('a drag without the button', () => stroke(400, y + 150, 400, y - 150, false), g => g.y > 60 && !g.selected);
      // The address bar, with the keyboard's own F11, Ctrl+L, End and Ctrl+C on the way.
      await begin(); await board.send(...hit('f11'), 2000, down('ctrl'), 50, ...hit('l'), up('ctrl'), 800, ...hit('end'), 400);
      const field = JSON.parse(await shell("$ErrorActionPreference='Stop'; Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes; Add-Type -Name D -Namespace N -MemberDefinition '[DllImport(\"user32.dll\")] public static extern bool SetProcessDPIAware();'; [void][N.D]::SetProcessDPIAware(); $e=[Windows.Automation.AutomationElement]::FocusedElement; $r=$e.Current.BoundingRectangle; @{ name=\"$($e.Current.Name)\"; at=@([int]$r.Left,[int]$r.Top,[int]$r.Right,[int]$r.Bottom) } | ConvertTo-Json -Compress")), [l, t, r, b] = field.at.map(v => v / ratio);
      await shell("Set-Clipboard 'nothing was copied'"); await sleep(400); await stroke(l + Math.min((r - l) * 0.8, 520), (t + b) / 2, l + 4, (t + b) / 2, true); await board.send(down('ctrl'), 50, ...hit('c'), up('ctrl'), 800); seen.address = { field, copied: await shell('Get-Clipboard -Raw') }; if (!/127\.0\.0\.1|8186/.test(seen.address.copied)) wrong.push('the address bar'); phoneShot('edge-address'); await deskShot('edge-address');
      if (wrong.length) throw Error(JSON.stringify({ wrong, ...seen })); return seen;
    } finally { server.close(); try { execFileSync('taskkill', ['/IM', 'msedge.exe', '/T', '/F'], { stdio: 'ignore' }); } catch { /* it had ended */ } browser.unref(); }
  });
  phoneShot('end'); try { writeFileSync(join(out, 'app-events.json'), JSON.stringify(await (await fetch(control + '/events')).json(), null, 1)); } catch { /* the server is gone */ }
}
spy?.kill(); glassLog?.kill(); logs = -1; logcat.kill(); await sleep(500); process.exit(steps.every(s => s.ok) && ready ? 0 : 1);
