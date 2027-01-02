// Drives the Android app on a running emulator the way a person does (adb only: taps, typing, the Home key),
// against host.mjs, and looks at what is really on the screen.
//   node run.mjs <app.apk> <output folder> [--only=step,step]
// Every step is written to result.json as passed or failed with a screenshot; nothing is tried again to pass.
import { execFileSync, spawn, spawnSync } from 'node:child_process';
import { createHash, randomBytes } from 'node:crypto';
import { mkdirSync, openSync, readFileSync, statSync, unlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { everyKey, keypad, numLock } from './keys.mjs';
import { heard } from './desktop-sound.mjs';

const [apk, out, ...rest] = process.argv.slice(2), app = 'me.totb.multitap_client', control = 'http://127.0.0.1:8081';
const only = rest.find(a => a.startsWith('--only='))?.slice(7).split(',');
mkdirSync(out, { recursive: true });
const sleep = ms => new Promise(r => setTimeout(r, ms)), began = Date.now();
const say = (...a) => console.log(((Date.now() - began) / 1000).toFixed(1).padStart(6), ...a);
// An adb that stops answering says which command it was.
const adbWithin = (ms, ...a) => {
  try { return execFileSync('adb', a, { maxBuffer: 64 << 20, timeout: ms }); } catch (e) { throw e.code === 'ETIMEDOUT' ? Error(`adb ${a.join(' ').slice(0, 80)}: no answer in ${ms / 1000} s`) : e; }
};
const adb = (...a) => adbWithin(120_000, ...a);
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
    return { label: [at.text, at['content-desc'], at.hint].filter(Boolean).join(' | '), kind: at.class, of: at.package, text: at.text, enabled: at.enabled === 'true', x: (b[0] + b[2]) >> 1, y: (b[1] + b[3]) >> 1, w: b[2] - b[0], h: b[3] - b[1] };
  }).filter(n => n.w > 0 && n.h > 0);
}
const see = (what, ms = 20_000) => until(`"${what}" on the screen`, ms, () => nodes().filter(n => n.enabled && what.test(n.label)).sort((a, b) => a.w * a.h - b.w * b.h)[0]);
const tap = (x, y) => sh('input', 'tap', String(x), String(y));
async function press(what, ms) { const { value: n } = await see(what, ms); tap(n.x, n.y); return n; }
// A text field has no name in the dump before Android 15 (its name is a hint there): the nth one from the top.
async function type(nth, text) {
  const { value: n } = await until(`text field ${nth + 1}`, 20_000, () => nodes().filter(v => v.enabled && v.kind === 'android.widget.EditText').sort((a, b) => a.y - b.y)[nth]);
  if (n.text === text) return;
  tap(n.x, n.y); await sleep(900);
  if (n.text) sh('input', 'keyevent', '123', ...Array(n.text.length).fill('67'));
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
// Yellow is the clip's, not the app's amber.
const colour = ([r, g, b]) => (r > 150 && g < 80 && b < 80 ? 'red' : g > 120 && r < 80 && b < 110 ? 'green' : b > 150 && r < 80 && g < 110 ? 'blue' : r > 170 && g > r * 0.85 && b < 90 ? 'yellow' : '');
// The test clip: red, green / blue, yellow quarters. Where they are, and how far (0 to 1000) the white square on the middle line has walked.
function picture() {
  const s = pixels(), box = {}, step = 4;
  for (let y = 0; y < s.h; y += step) for (let x = 0; x < s.w; x += step) {
    const c = colour(s.at(x, y)); if (!c) continue;
    const b = (box[c] ??= { x0: x, y0: y, x1: x, y1: y });
    b.x0 = Math.min(b.x0, x); b.x1 = Math.max(b.x1, x); b.y0 = Math.min(b.y0, y); b.y1 = Math.max(b.y1, y);
  }
  const { red, green, blue, yellow } = box;
  if (!red || !green || !blue || !yellow) return null;
  const width = green.x1 - red.x0, height = blue.y1 - red.y0, middle = red.y0 + (height >> 1), white = [];
  if (!(red.x1 <= green.x0 + step && blue.x1 <= yellow.x0 + step && red.y1 <= blue.y0 + step && green.y1 <= yellow.y0 + step)) return null;
  for (let x = red.x0; x <= green.x1; x++) if (s.at(x, middle).every(v => v > 225)) white.push(x);
  const square = white.length ? Math.round(((white[0] + white.at(-1)) / 2 - red.x0) * 1000 / width) : null;
  return { x: red.x0, y: red.y0, width, height, aspect: +(width / height).toFixed(2), square, screen: [s.w, s.h] };
}
// `still`: how long a picture may stay as it was before the interruption.
async function moving(what, ms, fits = () => true, still = 8000) {
  const first = await until(what + ': the picture', ms, () => { const p = picture(); return p && fits(p) ? p : null; });
  const next = await until(what + ': the picture moves', still, () => { const p = picture(); return p && p.square !== first.value.square ? p : null; });
  return { ms: first.ms, ...first.value, movedTo: next.value.square, movedMs: next.ms };
}
const front = () => /mCurrentFocus=.*me\.totb\.multitap_client/.test(sh('dumpsys', 'window')) ;
const running = () => { try { return sh('pidof', app).trim(); } catch { return ''; } };
const start = () => sh('am', 'start', '-W', '-n', app + '/.MainActivity').match(/TotalTime: (\d+)/)?.[1];

// From 1.1.51 the app says why its earlier run ended (Android 11 and later keep the reason), and does not ask
// about the sign-in that run left behind.
let version = '';
const since = v => version.localeCompare(v, 'en', { numeric: true }) >= 0;
async function signIn() { await type(0, 'probe'); await closeKeyboard(); await type(1, 'Probe-desk-1280'); await closeKeyboard(); await press(/^Sign in$/); }
async function connect() {
  const before = await state();
  await press(/^Stream$/, 30_000); await see(/^Connect to Probe desktop/);
  // The question may be read before its buttons are there.
  const { value: b } = await until('the Connect button in the question', 10_000, () => nodes().filter(n => n.enabled && /^Connect$/.test(n.label)).at(-1)); tap(b.x, b.y);
  await until('session.start at the Host', 20_000, async () => (await state()).starts > before.starts);
  // Android's own note about full screen, once for each app; it covers the picture until it is answered.
  for (const end = Date.now() + 8000; Date.now() < end;) { const note = nodes().find(n => /^got it$/i.test(n.label)); if (note) { tap(note.x, note.y); break; } if (picture()) break; await sleep(300); }
  return { ...await moving('connect', 20_000), source: (await state()).source, encoded: (await state()).encoded };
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
// What the phone's connections go over by default now.
function network() { const said = sh('dumpsys', 'connectivity'), id = said.match(/Active default network: (\w+)/)?.[1]; return said.split('\n').find(l => l.includes('NetworkAgentInfo') && l.includes(id))?.match(/Transports: (\w+)/)?.[1] ?? id; }
// How long the picture stood still while something is done to the path: the time over three looks in a row or more that
// found the square at one place. (Two can meet by chance: the square has over a hundred places. A look can take two seconds, and the
// square's way four: looks in step with it would find a moving square at one place.) A look that could not read the picture says
// nothing about it (`unread`).
async function watch(ms) {
  const from = Date.now(), seen = []; let last = null, same = 1, stoodMs = 0;
  while (Date.now() - from < ms) {
    const at = Date.now(), square = picture()?.square ?? null; seen.push([at - from, square]);
    if (square === null) continue;
    if (last && Math.abs(last.square - square) < 2) { if (++same > 2) stoodMs = Math.max(stoodMs, at - last.at); } else { last = { at, square }; same = 1; }
  }
  return { looks: seen.length, unread: seen.filter(v => v[1] === null).length, stoodMs, seen };
}

// phone-share-v1, the way a person does it: the phone's own Files app, "Share", Multitap, the place on the desktop.
const made = {};
function downloads(...names) {
  for (const name of names) if (!made[name]) {
    // One is a real picture (this screen), the other as large as a long video.
    const bytes = name.endsWith('.png') ? adb('exec-out', 'screencap', '-p') : randomBytes(60 << 20), path = join(out, name); writeFileSync(path, bytes);
    adb('push', path, '/sdcard/Download/' + name); if (bytes.length > 20 << 20) unlinkSync(path);
    made[name] = { path: name, size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex') };
  }
  if (Number(device.api) >= 29) sh('content', 'call', '--uri', 'content://media/', '--method', 'scan_volume', '--arg', 'external_primary');
}
async function share(...names) {
  downloads(...names);
  // The Files app starts anew each time: Android 12 can kill one that was asleep right as it is opened, and gives up ("Sync transaction while in frozen state").
  for (const files of ['com.google.android.documentsui', 'com.android.documentsui']) sh('am', 'force-stop', files);
  sh('am', 'start', '-W', '-a', 'android.intent.action.VIEW_DOWNLOADS');
  const { value: first } = await see(new RegExp('^' + names[0].replace('.', '\\.')), 20_000);
  sh('input', 'swipe', first.x, first.y, first.x, first.y, '900'); await see(/^Share$/);
  for (const name of names.slice(1)) { await press(new RegExp('^' + name.replace('.', '\\.'))); await see(new RegExp(`^${names.length} `)); }
  await press(/^Share$/);
  // The list of apps may be longer than the screen. Until it is there the Files app is what is seen, and its folder of received files is called Multitap too.
  const from = Date.now(); let app = null;
  for (let looks = 0; !app; looks++) { if (looks > 12) throw Error('Multitap is not among the apps to share with'); app = nodes().find(n => !/documentsui/.test(n.of) && /^Multitap$/.test(n.label)); if (!app) { if (looks > 2) sh('input', 'swipe', '540', '1900', '540', '900', '250'); await sleep(700); } }
  tap(app.x, app.y); return Date.now() - from;
}
// "Choose where", a tap on the picture, and what the desktop got, compared byte for byte.
async function drop(x, y, ...names) {
  // Where the picture is, before the question: it dims the picture. A question left open would dim it for the steps after this one.
  const before = (await state()).drops.length, { value: p } = await until('the picture under the shared files', 15_000, picture); await press(/^Choose where$/);
  try { await see(/^Tap where the files should go/); } catch (e) { sh('input', 'keyevent', '4'); throw e; }
  tap(Math.round(p.x + p.width * x), Math.round(p.y + p.height * y));
  // (63 MB took 10 to 72 s on GitHub's machines; how long is in the result.)
  const { value: got, ms } = await until('the files at the desktop', 180_000, async () => { const d = (await state()).drops[before]; return d && (d.ms || d.error) ? d : null; });
  if (got.error || got.result !== 'taken') throw Error('the desktop did not get them: ' + JSON.stringify(got));
  const want = names.map(n => made[n]).sort((a, b) => a.path.localeCompare(b.path)), have = got.items.map(({ path, size, sha256 }) => ({ path, size, sha256 })).sort((a, b) => a.path.localeCompare(b.path));
  if (JSON.stringify(want) !== JSON.stringify(have)) throw Error('not the same files: ' + JSON.stringify({ want, have }));
  if (Math.abs(got.x - x) > 0.02 || Math.abs(got.y - y) > 0.02) throw Error('not the place that was tapped: ' + JSON.stringify(got));
  return { ms, x: got.x, y: got.y, bytes: have.reduce((sum, f) => sum + f.size, 0), sendMs: got.ms };
}

// home-shortcuts-v1, the way a person does it: the phone's own home screen and list of apps.
const named = name => nodes().filter(n => n.label.split(' | ').includes(name)).sort((a, b) => a.w * a.h - b.w * b.h)[0];
// The app's icon is held until its menu names the desktop: on the home screen where the launcher put it there by itself (Android 14 and
// later), else in the list of apps. A launcher that was still moving takes a hold for something else, so it is done up to three times;
// how often, and what each hold showed, is in the result.
async function hold(name) {
  for (let tries = 1; ; tries++) {
    sh('input', 'keyevent', '3'); await sleep(2500);
    let icon = tries === 2 ? null : named('Multitap'); const where = icon ? 'home' : 'apps';
    if (!icon) sh('input', 'swipe', '540', '1400', '540', '200', '250');
    for (let looks = 0; !icon; looks++) { if (looks > 10) throw Error('Multitap is not in the list of apps'); await sleep(1500); icon = named('Multitap'); if (!icon && looks > 2) sh('input', 'swipe', '540', '1700', '540', '900', '300'); }
    sh('input', 'swipe', icon.x, icon.y, icon.x, icon.y, '1200');
    for (const until = Date.now() + 8000; Date.now() < until;) { const item = named(name); if (item) return { item, tries, where }; await sleep(300); }
    writeFileSync(join(out, `shortcut-hold-${tries}.png`), adb('exec-out', 'screencap', '-p'));
    if (tries === 3) throw Error(`no ${name} in the menu of the icon (${where})`);
  }
}
// ⋯ on the card of the desktop that can be connected to: its name is a tooltip, which the dump does not have.
async function manage() {
  const { value: stream } = await see(/^Stream$/);
  const { value: more } = await until('⋯ on the card', 10_000, () => nodes().filter(n => n.enabled && !n.label && n.kind === 'android.widget.Button' && n.y < stream.y && n.w < 200).sort((a, b) => b.y - a.y || b.x - a.x)[0]);
  tap(more.x, more.y);
}
async function homeIcon(name) {
  sh('input', 'keyevent', '3'); await sleep(1500);
  for (let page = 0; page < 5; page++) { const icon = named(name); if (icon) return { ...icon, page }; sh('input', 'swipe', '900', '1100', '150', '1100', '200'); await sleep(1200); }
  throw Error(`no ${name} on the home screen`);
}
// The question of the desktop chosen, answered with a no: the list is there again.
async function asked() {
  const { ms } = await see(/^Connect to Probe desktop/, 30_000);
  const { value: no } = await until('the Cancel button in the question', 10_000, () => nodes().filter(n => n.enabled && /^Cancel$/.test(n.label)).at(-1)); tap(no.x, no.y); await see(/^Stream$/); return ms;
}

// A pointing device the way the kernel reports a real one, for as long as Android's own `uinput` command runs (from Android 12 on). What
// its reports mean is Android's to say, as with one that is really there; Android's `input` command says it by itself, and otherwise.
const canPlug = () => Number(device.api) >= 31;
// Each has a product number of its own: from Android 13 on two of the same maker, product and place are one device with two parts.
const PRODUCTS = [];
async function plug(name, keys, { rel = [], abs = {}, props = [] }) {
  const on = spawn('adb', ['shell', 'uinput', '-'], { stdio: ['pipe', 'ignore', 'ignore'] }), put = o => on.stdin.write(JSON.stringify({ id: 1, ...o }) + '\n');
  on.stdin.on('error', () => { /* an adb that has ended: the step misses what the device should have done */ });
  const axes = Object.entries(abs).map(([code, [maximum, resolution = 0]]) => ({ code: Number(code), info: { value: 0, minimum: 0, maximum, fuzz: 0, flat: 0, resolution } }));
  const bits = [[100, [1, ...(rel.length ? [2] : []), ...(axes.length ? [3] : [])]], [101, keys], [102, rel], [103, axes.map(a => a.code)], [110, props]];
  put({ command: 'register', name, vid: 0x18d1, pid: PRODUCTS.indexOf(name) < 0 ? 0xabc0 + PRODUCTS.push(name) - 1 : 0xabc0 + PRODUCTS.indexOf(name), bus: 'usb', configuration: bits.filter(([, data]) => data.length).map(([type, data]) => ({ type, data })), abs_info: axes });
  // What is sent before Android has taken the device in is lost.
  await until(name + ' at Android', 20_000, () => sh('dumpsys', 'input').includes(name)); await sleep(1000);
  return {
    // Reports (type, code, value, and again) 10 ms apart by the phone's own clock; a number between them waits that much longer.
    async send(...steps) {
      let ms = 0; if (Number(device.api) >= 35) put({ command: 'updateTimeBase' });  // from Android 15 on it counts the waits from there
      for (const step of steps) { const report = Array.isArray(step), wait = report ? 10 : step; if (report) put({ command: 'inject', events: [...step, 0, 0, 0] }); put({ command: 'delay', duration: wait }); ms += wait; }
      await sleep(ms);
    },
    // Reports as fast as a real mouse says them, `gap` ms apart.
    async quick(gap, ...reports) {
      if (Number(device.api) >= 35) put({ command: 'updateTimeBase' });
      for (const report of reports) { put({ command: 'inject', events: [...report, 0, 0, 0] }); if (gap) put({ command: 'delay', duration: gap }); }
      await sleep(gap * reports.length + 100);
    },
    async unplug() { on.stdin.end(); await until(name + ' unplugged', 10_000, () => on.exitCode !== null || on.signalCode !== null); },
  };
}
// Fingers on a touchpad of 97 x 53 mm that can be pressed (Android's own tests have this one), 15 mm beside each other: how far they are
// from its middle, in mm. A tap is short: it goes in one send, or this machine would decide how long it was.
const PAD = [[272, 325, 328, 330, 333, 334, 335], { props: [0, 2], abs: { 47: [9], 48: [15], 49: [15], 52: [1], 53: [1936, 20], 54: [1057, 20], 55: [2], 57: [65535], 58: [255] } }];
let contacts = 0;
const fingers = (n, [x, y], first = () => []) => Array.from({ length: n }, (_, f) => [3, 47, f, ...first(), 3, 53, 750 + 300 * f + Math.round(20 * x), 3, 54, 525 + Math.round(20 * y)]).flat();
const down = (n, at = [0, 0]) => [...fingers(n, at, () => [3, 57, ++contacts, 3, 48, 6, 3, 49, 6, 3, 58, 60]), 1, 330, 1, 1, n > 1 ? 333 : 325, 1];
const slide = (n, from, to, ms) => Array.from({ length: ms / 10 }, (_, i) => fingers(n, from.map((v, a) => v + (to[a] - v) * (i + 1) * 10 / ms)));
const up = n => [...Array.from({ length: n }, (_, f) => [3, 47, f, 3, 57, -1]).flat(), 1, 330, 0, 1, n > 1 ? 333 : 325, 0];
// A finger that rests is never quite still: how hard it presses changes a little. Android 14 needs that: it takes the pressed pad for a
// click only with the next report that comes 50 ms after it or later (its log: "No timer provider has been set").
const tremble = (n, at, ms) => Array.from({ length: ms / 10 }, (_, i) => fingers(n, at, () => [3, 58, 60 + (i + 1) % 2]));
// The last events Android itself gave out: whether one that never reached the desktop was the phone's or the app's.
const given = () => (sh('dumpsys', 'input').split('RecentQueue:')[1] ?? '').split('\n').slice(1, 11).map(l => l.match(/source=([\w|]+).*?action=([\w()]+).*?buttonState=(0x\w+)/)?.slice(1).join(' ')).filter(Boolean).join(', ');
// The keys among them, whole: who said each and with what.
const givenKeys = () => (sh('dumpsys', 'input').split('RecentQueue:')[1] ?? '').split('\n').slice(1, 11).filter(l => /KeyEvent/.test(l)).map(l => l.trim().slice(0, 260));
// What the desktop hears while something is done with a pointer: the last of so many events of one kind. The first move a new pointing device
// makes only tells an app of Flutter's that the device is there; and what Android gives out while the machine is held up reaches the app as
// one move. So a pointer that is to be heard moves for as long as a hand does, not for a tenth of a second.
async function hears(event, count, act) {
  const before = (await state()).inputs[event] ?? 0; await act();
  try { await until(`${count} ${event} at the Host`, 5000, async () => ((await state()).inputs[event] ?? 0) >= before + count); }
  catch (error) { throw Error(`${error.message}; heard ${((await state()).inputs[event] ?? 0) - before}; Android gave out: ${given()}`); }
  return (await state()).taps.filter(t => t.event === event).slice(-count);
}
const onlyMoved = /; heard 0; Android gave out: (MOUSE HOVER_MOVE|MOUSE_RELATIVE MOVE) 0x0+(, \1 0x0+)*$/;
const near = (a, b) => Math.abs(a.x - b.x) < 0.01 && Math.abs(a.y - b.y) < 0.01;
// One click of this button, down and up again where the pointer is. A pen that is sent as a pen takes the pointer along (Windows' cursor
// follows a pen in range: tools/windows-desktop-qa/pen.mjs), so the pointer is where the last move or the last pen frame was.
async function click(button, act) {
  const [first, last] = await hears('button', 2, act), pointer = (await state()).taps.filter(t => t.event === 'move' || t.event === 'pen').at(-1), said = JSON.stringify({ pointer, first, last });
  if (first.button !== button || last.button !== button || !first.down || last.down) throw Error(`not one ${button} click: ${said}`); if (!pointer || !near(first, pointer) || !near(last, pointer)) throw Error('not where the pointer is: ' + said);
  return [first.x, first.y].map(v => +v.toFixed(3));
}

// Every button the desktop hears while something is done, and nothing more of them half a second later.
async function buttons(act) {
  const before = (await state()).inputs.button ?? 0; await act(); await sleep(500); const s = await state(), n = (s.inputs.button ?? 0) - before;
  return n ? s.taps.filter(t => t.event === 'button').slice(-n).map(t => `${t.button} ${t.down ? 'down' : 'up'}`).join(', ') : '';
}

async function fromTheIcon() {
  const { item, ...held } = await hold('Probe desktop'), seen = { held };
  writeFileSync(join(out, 'shortcut-menu.png'), adb('exec-out', 'screencap', '-p')); tap(item.x, item.y); seen.menuMs = await asked();
  await manage(); const { value: row } = await see(/^Add to Home screen$/);
  writeFileSync(join(out, 'shortcut-card.png'), adb('exec-out', 'screencap', '-p')); const now = named('Add to Home screen'); tap(row.x, row.y);
  await until("Android's own question", 15_000, () => !front()).catch(e => { throw Error(`${e.message}; the row was at ${[row.x, row.y, row.w, row.h]}, then at ${now && [now.x, now.y, now.w, now.h]}`); });
  writeFileSync(join(out, 'shortcut-pin.png'), adb('exec-out', 'screencap', '-p')); await press(/^add (automatically|to home screen)$/i);
  await until('the app again', 15_000, () => { if (front()) return true; const p = sh('dumpsys', 'shortcut'); return /\bPin\b/.test(p.split(app).slice(1).join('')); });
  const told = sh('dumpsys', 'shortcut'); if (told.includes('10.0.2.2')) throw Error("the server's address is in what the launcher can read");
  const icon = await homeIcon('Probe desktop'); writeFileSync(join(out, 'shortcut-home.png'), adb('exec-out', 'screencap', '-p')); tap(icon.x, icon.y);
  return { ...seen, page: icon.page, homeMs: await asked() };
}

const steps = {
  async install() { adb('install', '-r', apk); try { sh('pm', 'grant', app, 'android.permission.POST_NOTIFICATIONS'); } catch { /* before Android 13 */ } return version = sh('dumpsys', 'package', app).match(/versionName=(\S+)/)?.[1] ?? ''; },
  async open() { const ms = start(); await see(/Server setup needed/, 40_000); return { startMs: Number(ms) }; },
  async server() {
    await press(/Server setup needed/); await type(0, 'http://10.0.2.2:8080'); await closeKeyboard();
    await press(/^Test connection$/); await press(/^Use HTTP for this address$/); const { value } = await see(/Connection OK/); await press(/^Save$/); return value.label;
  },
  async signIn() { await signIn(); const { ms } = await see(/Probe desktop/, 30_000); return { listMs: ms }; },
  // Auto sign-out by its name with its switch on the list itself: off and on again, as the server says; then with the device on its side.
  async autoSignOut() {
    if (!since('1.1.65')) return 'from 1.1.65';
    const time = /^Auto sign-out in \d+(:\d\d| min)/;  // up to 1.1.67 the seconds too
    if (since('1.1.66')) {
      const n = await press(time); const { ms } = await see(/^Auto sign-out off/, 10_000); writeFileSync(join(out, 'auto-sign-out.png'), adb('exec-out', 'screencap', '-p'));
      await press(/^Auto sign-out off/); await see(time, 10_000);
      sh('settings', 'put', 'system', 'accelerometer_rotation', '0'); sh('settings', 'put', 'system', 'user_rotation', '1');
      try {
        const { value: wide } = await until('the switch beside the filters', 15_000, () => { const all = nodes(), at = all.find(v => time.test(v.label)); return at && Math.max(...all.map(v => v.x + v.w / 2)) > Math.max(...all.map(v => v.y + v.h / 2)) ? at : null; });
        await sleep(1000); writeFileSync(join(out, 'auto-sign-out-wide.png'), adb('exec-out', 'screencap', '-p')); return { offMs: ms, control: [n.w, n.h], onItsSide: [wide.w, wide.h] };
      } finally { sh('settings', 'put', 'system', 'user_rotation', '0'); await sleep(1500); }
    }
    // In 1.1.65 the time left opened the switch.
    await press(time); await see(/^Without input, you're signed out in/);
    const { value: control } = await until('the switch', 10_000, () => nodes().filter(n => n.enabled && /^Auto sign-out$/.test(n.label)).sort((a, b) => b.x - a.x)[0]);
    tap(control.x, control.y); const { ms } = await see(/^This time you stay signed in without input/, 10_000); writeFileSync(join(out, 'auto-sign-out.png'), adb('exec-out', 'screencap', '-p'));
    tap(control.x, control.y); await see(/^Without input, you're signed out in/, 10_000); sh('input', 'keyevent', '4'); await see(time); return { offMs: ms, control: [control.w, control.h] };
  },
  // both-devices-v1: the account's PC signs in too (other-device.mjs). Nothing is asked. From 1.1.72 on the list says so, also with the phone on
  // its side, where the desktop's button stays on the screen, and its button signs the PC out.
  async pcToo() {
    await act('pcin'); const { other } = await state(); if (other.answer !== 'signed in') throw Error('the PC was not signed in: ' + other.answer);
    const line = /^Also signed in on a PC/, gone = () => { const all = nodes(); return all.length > 3 && !all.some(n => line.test(n.label)); };
    if (!since('1.1.72')) { await sleep(3000); if (!gone()) throw Error('an app before 1.1.72 says so'); await see(/Probe desktop/); await act('otheraway'); return 'signed in beside it; from 1.1.72 the app says so'; }
    const { ms } = await see(line, 15_000), { value: b } = await see(/^Sign out PC$/); writeFileSync(join(out, 'pc-too.png'), adb('exec-out', 'screencap', '-p'));
    const seen = { saidMs: ms, button: [b.w, b.h] };
    sh('settings', 'put', 'system', 'accelerometer_rotation', '0'); sh('settings', 'put', 'system', 'user_rotation', '1');
    try {
      const { value: wide } = await until('the line and the button of the desktop, on its side', 15_000, () => { const all = nodes(), at = all.find(n => line.test(n.label)), go = all.find(n => /^Stream$/.test(n.label)), w = Math.max(...all.map(n => n.x + n.w / 2)), h = Math.max(...all.map(n => n.y + n.h / 2)); return at && go && w > h && go.y < h ? { line: [at.y, at.h], stream: [go.y, go.h], screen: [w, h] } : null; });
      await sleep(1000); writeFileSync(join(out, 'pc-too-wide.png'), adb('exec-out', 'screencap', '-p')); seen.onItsSide = wide;
    } finally { sh('settings', 'put', 'system', 'user_rotation', '0'); await sleep(1500); }
    await press(/^Sign out PC$/); await see(/^Sign out on the PC\?/); await sleep(700); writeFileSync(join(out, 'pc-question.png'), adb('exec-out', 'screencap', '-p'));
    if ((await state()).other.ended) throw Error('the PC was signed out before the answer');
    await press(/^Sign out PC$/); await until('the PC hears that it is signed out', 10_000, async () => (await state()).other.ended === 'pc_login_replaced'); await until('the line goes', 10_000, gone); return seen;
  },
  // The desktop in the menu of the app's icon, then on the home screen by itself.
  async shortcut() {
    if (!since('1.1.68')) return 'from 1.1.68';
    // Whatever stops it, the steps after it find the list in front.
    try { return await fromTheIcon(); } catch (e) {
      writeFileSync(join(out, 'shortcut-stopped.png'), adb('exec-out', 'screencap', '-p')); if (!front()) start();
      const open = nodes().find(n => n.enabled && /^(Dismiss|Cancel)$/.test(n.label)); if (open) tap(open.x, open.y); throw e;
    } finally { if (!front()) start(); }
  },
  connect,
  async touch() {
    const p = picture(), before = await state(); if (!p) throw Error('no picture'); tap(p.x + p.width * 3 / 4, p.y + p.height / 4);
    const { ms } = await until('a click at the Host', 5000, async () => ((await state()).inputs.button ?? 0) > (before.inputs.button ?? 0)); return { ms, taps: (await state()).taps.slice(-3) };
  },
  // A keyboard cover's or Bluetooth touchpad: the pointer follows one finger, a tap and a press click where it is, the pressed pad drags,
  // two fingers turn the wheel and press nothing. A finger on the glass is one again afterwards.
  async touchpad() {
    if (!since('1.1.69')) return 'from 1.1.69'; if (!canPlug()) return 'Android has no such command before 12';
    const p = picture(), seen = {}; if (!p) throw Error('no picture');
    // Android 14 takes a tap on the touchpad for a click only once this is turned on in its settings.
    if (Number(device.api) >= 34) sh('settings', 'put', 'system', 'touchpad_tap_to_click', '1');
    const pad = await plug('Multitap touchpad', ...PAD);
    try {
      const stroke = () => [down(1, [0, -4]), 60, ...slide(1, [0, -4], [0, 4], 200), 100, up(1), 300];
      seen.at = (await hears('move', 1, () => pad.send(...stroke(), ...stroke(), ...stroke(), 200))).map(m => [m.x, m.y]);
      seen.tap = await click('left', () => pad.send(down(1), 60, up(1), 500));
      if (Number(device.api) >= 34) seen.twoFingerTap = await click('right', () => pad.send(down(2), 60, up(2), 500));  // Android 12 and 13 have none
      // The page goes with the fingers: up is a wheel turned towards the person. They rest before they lift, so nothing glides on.
      for (const [way, y] of [['up', -9], ['down', 9]]) {
        const before = await state(); await pad.send(down(2, [0, -y]), 120, ...slide(2, [0, -y], [0, y], 300), 150, up(2), 600);
        const after = await state(), turned = after.wheel.y - before.wheel.y; seen[way] = +(turned / 120).toFixed(2);
        if (Math.sign(turned) !== Math.sign(y) || after.inputs.button !== before.inputs.button) throw Error(`two fingers ${way}: ${JSON.stringify({ turned, buttons: after.inputs.button - before.inputs.button })}`);
      }
      // Across as well: to the left is a wheel turned to the right. (App 1.1.87 went the other way on Android 17, 53278516108.)
      if (since('1.1.88') || only) for (const [way, x] of [['left', -9], ['right', 9]]) {
        const before = await state(); await pad.send(down(2, [-x, 0]), 120, ...slide(2, [-x, 0], [x, 0], 300), 150, up(2), 600);
        const after = await state(), turned = after.wheel.x - before.wheel.x; seen[way] = +(turned / 120).toFixed(2);
        if (Math.sign(turned) === Math.sign(x) || after.inputs.button !== before.inputs.button) throw Error(`two fingers ${way}: ${JSON.stringify({ turned, buttons: after.inputs.button - before.inputs.button })}`);
      }
      const [held] = await hears('button', 1, () => pad.send(down(1, [0, 5]), 150, [1, 272, 1], ...tremble(1, [0, 5], 200))), [left] = await hears('button', 1, () => pad.send(...slide(1, [0, 5], [0, -5], 300), 100, [1, 272, 0], 200, up(1), 300));
      // A drag ends somewhere else than it began: by more than a few pixels. A hundredth of the picture (near) is too much to ask: for this
      // stroke Android 14 and 16 move the pointer 0.9 to 3 hundredths, as the machine's timing has it (the runs of 12-30 and 12-31).
      const moved = (a, b) => Math.abs(a.x - b.x) > 0.004 || Math.abs(a.y - b.y) > 0.004;
      const dragged = (first, last) => { if (first.button !== 'left' || !first.down || last.button !== 'left' || last.down || !moved(first, last)) throw Error('not a drag: ' + JSON.stringify([first, last])); return [first, last].map(b => [b.x, b.y]); };
      seen.drag = dragged(held, left);
      // A tap whose finger comes back at once and moves on drags too. Android 14 has no such thing, and later ones once it is turned on.
      if (since('1.1.70') && Number(device.api) !== 34) {
        if (Number(device.api) > 34) { sh('settings', 'put', 'system', 'touchpad_tap_dragging', '1'); await sleep(1000); }
        // Android takes only a short touch for a tap, and a machine that is held up makes it longer. Then Android itself gives out a pointer
        // that moves and no button, which says nothing about the app: done again, twice at most, and the result says how often.
        for (seen.tapNotTaken = 0; !seen.tapDrag;) try {
          seen.tapDrag = dragged(...await hears('button', 2, () => pad.send(down(1, [0, 5]), 60, up(1), 60, down(1, [0, 5]), 60, ...slide(1, [0, 5], [0, -5], 300), 100, up(1), 500)));
        } catch (error) { if (!onlyMoved.test(error.message) || ++seen.tapNotTaken > 2) throw error; }
      }
      seen.finger = await click('left', () => tap(Math.round(p.x + p.width * 3 / 4), Math.round(p.y + p.height / 4)));
    } finally { await pad.unplug(); }
    return seen;
  },
  // A real mouse: both buttons where the pointer is, and one notch of the wheel is one (120), as on a PC.
  async mouse() {
    if (!canPlug()) return 'Android has no such command before 12';
    const mouse = await plug('Multitap mouse', [272, 273, 274], { rel: [0, 1, 6, 8] }), seen = {};
    try {
      seen.at = (await hears('move', 1, () => mouse.send(...Array(10).fill([[2, 1, 4], 50]).flat(), 300))).map(m => [m.x, m.y]);
      for (const [button, key] of [['left', 272], ['right', 273]]) seen[button] = await click(button, () => mouse.send([1, key, 1], 80, [1, key, 0], 300));
      const before = (await state()).wheel.y; await mouse.send(...Array(3).fill([[2, 8, -1], 400]).flat(), 500); seen.threeNotches = +(((await state()).wheel.y - before) / 120).toFixed(2);
      if (since('1.1.69') && seen.threeNotches !== -3) throw Error('three notches towards the person came as ' + seen.threeNotches);
    } finally { await mouse.unplug(); }
    return seen;
  },
  // A pen. Where the desktop takes one (pen-input-v1) it hears the pen itself and no mouse button: over the picture (and not away before it
  // goes down, although Android ends the hover before every contact), down with its
  // pressure and lean, along, up; at rest, where the app says by itself that the pen is still there (Android says nothing of a pen that
  // does not move, and the desktop takes a silent one away); down and up with the side button; away. Elsewhere the pen is a mouse: two
  // taps, the second a little beside the first, are two at one place (Windows takes them for a double click only there). Then the pen
  // leaves, and a finger is one again.
  async pen() {
    if (!since('1.1.69')) return 'from 1.1.69'; if (!canPlug()) return 'Android has no such command before 12';
    const p = picture(); if (!p) throw Error('no picture'); const [w, h] = p.screen, at = (x, y) => [3, 0, Math.round(p.x + p.width / 2) + x, 3, 1, Math.round(p.y + p.height / 3) + y];
    // Its lean: 0 to 180 with 90 upright, in degrees (Android's reading of an axis without a unit).
    const pen = await plug('Multitap pen', [320, 330, 331], { props: [1], abs: { 0: [w - 1], 1: [h - 1], 24: [4095], 26: [180], 27: [180] } }), tip = [[1, 330, 1, 3, 24, 2000], 40, [1, 330, 0, 3, 24, 0]];
    const finger = () => click('left', () => tap(Math.round(p.x + p.width * 3 / 4), Math.round(p.y + p.height / 4)));
    try {
      if ((await state()).pen) {
        const before = (await state()).inputs, restMs = 8000;
        await pen.send([1, 320, 1, ...at(0, 0), 3, 26, 120, 3, 27, 90], 100, at(2, 1), 100, [1, 330, 1, 3, 24, 2000], ...Array.from({ length: 6 }, (_, i) => at(10 * (i + 1), 0)), [1, 330, 0, 3, 24, 0], restMs, [1, 331, 1], 60, ...tip, 60, [1, 331, 0], 60, [1, 320, 0], 300);
        const frames = (await until('the pen away at the Host', 5000, async () => { const s = await state(), n = (s.inputs.pen ?? 0) - (before.pen ?? 0), all = s.taps.filter(t => t.event === 'pen').slice(-n); return n > 0 && all.at(-1).phase === 'out' && all; })).value;
        const fail = why => { throw Error(`${why}: ${JSON.stringify(frames.map(f => ({ ...f, event: undefined, at: f.at - frames[0].at })))}`); };
        if (!/^(hover )+down (move )+up (hover )+down (move )*up (hover )*out$/.test(frames.map(f => f.phase).join(' '))) fail('not a pen over the picture, down, along, up, at rest, down, up and away');
        const downs = frames.flatMap((f, i) => f.phase === 'down' ? [i] : []), ups = frames.flatMap((f, i) => f.phase === 'up' ? [i] : []), [one, two] = downs.map(i => frames[i]), end = frames[ups[0]];
        const first = frames.slice(downs[0], ups[0] + 1), second = frames.slice(downs[1], ups[1] + 1), rest = frames.slice(ups[0] + 1, downs[1]);
        if (Math.abs(one.x - 0.5) > 0.01 || Math.abs(one.y - 1 / 3) > 0.01) fail('the pen went down somewhere else than where it was put');
        if (Math.abs(end.x - one.x - 60 / p.width) > 0.01 || Math.abs(end.y - one.y) > 0.01) fail('the pen did not go 60 px to the right');
        if (first.slice(0, -1).some(f => !(Math.abs(f.pressure - 2000 / 4095) < 0.02))) fail('not the pressure of the pen');
        // Which way the pen leans goes from Android 14 on: on 12 a pen of 30 degrees to the right came as one to the left (the run of 12-30).
        const leans = Number(device.api) >= 34;
        if (leans ? first.slice(0, -1).some(f => !(Math.abs(f.tiltX - 30) <= 2 && Math.abs(f.tiltY) <= 2)) : frames.some(f => 'tiltX' in f || 'tiltY' in f)) fail(leans ? 'not the lean of the pen (30 degrees to the right)' : 'a lean of the pen below Android 14');
        if (first.some(f => f.barrel || f.eraser) || second.some(f => f.barrel !== true || f.eraser)) fail('the side button is not on the second stroke only');
        // The app's own word between the strokes: not what followed the pen's lifting at once, and not the side button's.
        const still = rest.filter(f => !f.barrel && f.at - end.at > 4000 && f.at - end.at < restMs - 500);
        if (!still.length) fail('nothing said of a pen that rests over the picture');
        const after = (await state()).inputs; if ((after.button ?? 0) !== (before.button ?? 0)) fail('a mouse button beside the pen');
        return { frames: frames.length, hovers: frames.filter(f => f.phase === 'hover').length, moves: first.length - 2, at: [one.x, one.y].map(v => +v.toFixed(3)), pressure: +one.pressure.toFixed(3), tilt: leans ? [one.tiltX, one.tiltY].map(v => +v.toFixed(1)) : 'not sent below Android 14', stillMs: still.map(f => f.at - end.at), finger: await finger() };
      }
      const taps = await hears('button', 4, () => pen.send([1, 320, 1, ...at(0, 0)], 60, ...tip, 50, at(9, 6), 30, ...tip, 60, [1, 320, 0], 300)), [one] = taps, apartMs = taps[2].at - one.at;
      // Within half a second they are one double tap; a machine that was slower than that says nothing about the app.
      if (apartMs > 500) throw Error(`the two taps came ${apartMs} ms apart: too slow to tell`);
      if (taps.some((t, i) => t.button !== 'left' || t.down !== (i % 2 === 0) || t.x !== one.x || t.y !== one.y)) throw Error('not two taps at one place: ' + JSON.stringify(taps));
      return { mouse: true, apartMs, at: [one.x, one.y], finger: await finger() };
    } finally { await pen.unplug(); }
  },
  // The desktop's sound beside the phone's own: a short one only lowers the phone's music, one that goes on pauses it, and Android has
  // both back once the desktop is quiet. The silent packets of a program that only holds its sound device open ask for nothing. With
  // nothing to play the thread for it rests (it woke 200 times a second).
  async sound() {
    if (!since('1.1.69')) return 'from 1.1.69';
    const holds = () => (sh('dumpsys', 'audio').split('Audio Focus stack entries')[1] ?? '').split(/\r?\n\r?\n/)[0].split('\n').filter(l => l.includes(`pack: ${app} `)).map(l => l.match(/gain: (\w+)/)?.[1]).at(-1) ?? 'nothing';
    const seen = {}, turns = async (want, ms) => { try { return (await until(want, ms, () => holds() === want)).ms; } catch { throw Error(`the app holds ${holds()}, not ${want}, after ${ms} ms: ${JSON.stringify(seen)}`); } };
    await turns('nothing', 8000); await act('silentsound'); await sleep(2500); seen.silentPackets = holds(); if (seen.silentPackets !== 'nothing') throw Error('silence asked for ' + seen.silentPackets);
    await act('tone'); seen.shortMs = await turns('GAIN_TRANSIENT_MAY_DUCK', 3000); seen.shortOverMs = await turns('nothing', 7000);
    await act('longtone'); seen.longMs = await turns('GAIN_TRANSIENT_MAY_DUCK', 3000); seen.longerMs = await turns('GAIN_TRANSIENT', 6000); seen.longOverMs = await turns('nothing', 16_000);
    // How often each thread of the app has gone to sleep and woken so far.
    const woken = () => Object.fromEntries(sh(`for t in /proc/${running()}/task/*; do echo "$(cat $t/comm)|$(grep ^voluntary $t/status | tr -dc 0-9)"; done`).split('\n').map(l => l.trim().split('|')).filter(v => v[1]).map(([name, n]) => [name, Number(n)]));
    await act('hold');
    try {
      await sleep(3000); const before = woken(), at = Date.now(); await sleep(10_000); const after = woken(), seconds = (Date.now() - at) / 1000;
      seen.wakes = Object.fromEntries(['Multitap audio', 'Multitap UDP'].map(name => [name, Math.round((after[name] - before[name]) / seconds)]));
    } finally { await act('move'); }
    if (!(seen.wakes['Multitap audio'] <= 10)) throw Error('the sound thread does not rest: ' + JSON.stringify(seen));
    return { ...seen, sounds: (await state()).sounds, ...await moving('still open', 15_000) };
  },
  // While a desktop is open. It stands still for this: a screen that never rests cannot be read.
  async share() {
    if (!since('1.1.63')) return 'from 1.1.63';
    const { starts } = await state(); await act('hold');
    try { const listMs = await share('probe-1.png'); const seen = await drop(0.25, 0.75, 'probe-1.png'); if ((await state()).starts !== starts) throw Error('a new session instead of the same one'); return { listMs, ...seen }; } finally { await act('move'); }
  },
  // phone-save-v1: what was copied on the desktop, from the menu into this device's downloads, compared byte for byte.
  async save() {
    if (!since('1.1.64')) return 'from 1.1.64';
    const home = '/sdcard/Download/Multitap', here = path => sh('sha256sum', `'${home}/${path}'`).split(' ')[0], seen = {};
    const ask = async () => { await press(/^Open menu/); await press(/^Shared folder/); await press(/^Get copied files$/); };
    const same = async (rename = p => p) => { for (const f of (await state()).copied) { const got = here(rename(f.path)); if (got !== f.sha256) throw Error(`not the same file: ${f.path} ${got}`); } };
    await act('hold');
    try {
      await act('copynothing'); await ask();
      // Android 9 asks for its storage permission, once, before anything is asked of the desktop.
      if (Number(device.api) < 29) await press(/^allow$/i, 10_000);
      seen.nothingMs = (await see(/^No file is copied on the desktop/)).ms;
      await act('copyfolder'); await ask();
      seen.folderMs = (await see(/^Saved 3 files$/, 60_000)).ms; await same();
      // The same again: beside it, not into it.
      await ask(); await see(/^Saved 3 files$/, 60_000); await same(p => p.replace(/^Reports\//, 'Reports (1)/').replace(/^desk-2\.txt$/, 'desk-2 (1).txt'));
      seen.files = sh('find', home, '-type', 'f').trim().split(/\r?\n/).map(p => p.slice(home.length + 1)).sort();
      const sums = where => sh('sha256sum', where).trim().split(/\r?\n/).map(line => line.split(/\s+/)[0]), one = async () => (await state()).copied[0].sha256;
      // A picture that was copied itself, not its file: among the pictures.
      await act('copyimage'); await ask(); await see(/^Saved Multi.*\.png$/, 30_000); if (!sums("'/sdcard/Pictures/Multitap/'*.png").includes(await one())) throw Error('the copied picture is not there');
      // Android numbers a name that is taken up to (31) only.
      sh(`echo x > '${home}/many.txt'; for i in $(seq 1 31); do echo x > "${home}/many ($i).txt"; done`);
      await act('copymany'); await ask(); await see(/^Saved many/, 30_000); if (!sums(`'${home}/'many*`).includes(await one())) throw Error('the file with a name taken 32 times is not there');
      seen.many = sh(`ls '${home}'`).trim().split(/\r?\n/).filter(n => /^many/.test(n)).length;
      await act('copypicture'); await ask(); await see(/^Saved desk-3\.png$/, 30_000); await same();
      await press(/^Open$/); seen.opened = (await until('another app with the picture', 15_000, () => !front() && sh('dumpsys', 'window').match(/mCurrentFocus=.* ([\w.]+)\//)?.[1])).value;
      // A picture app that has only just come up may not hear the first Back, or shows its album with it: pressed again, as a person would.
      seen.backs = 0; while (!front()) { if (++seen.backs > 4) throw Error('Back does not lead to this app again'); await sleep(1500); if (!front()) sh('input', 'keyevent', '4'); for (let wait = 0; wait < 8 && !front(); ++wait) await sleep(250); }
    } finally { await act('move'); }
    return { ...seen, ...await moving('still open', 15_000) };
  },
  // A folder of this phone, shared the way a person does it: from Android 11 on in the app's own list, once Android's page has allowed all
  // files. Then the desktop asks what its file system asks while a window shows the folder: its time again and again, and its names once
  // that has moved. So a picture that another app saves through the phone's list of pictures, as its camera does, has to move the time as
  // well: Android tells the old one to whoever asks by path, and up to 1.1.70 the app passed that on.
  async folder() {
    if (Number(device.api) < 30) return 'Android has a list of its own before 11'; if (!since('1.1.71') && !only) return 'from 1.1.71';
    const home = '/sdcard/DCIM/probe', seen = {}, ask = async op => { const m = await (await fetch(`${control}/drive/${op}/`)).json(); if (!m.ok) throw Error(`${op}: ${m.error}`); return m; };
    const time = async () => (await ask('stat')).entry.modified, media = 'content://media/external/images/media';
    const save = name => sh(`content insert --uri ${media} --bind _display_name:s:${name} --bind relative_path:s:DCIM/probe/ --bind mime_type:s:image/jpeg; id=$(content query --uri ${media} --projection _id --where "_display_name='${name}'" | sed -n 's/.*_id=\\([0-9]*\\).*/\\1/p' | head -1); echo picture | content write --uri ${media}/$id`);
    const moves = async (what, change) => {
      const was = await time(); await sleep(1100); if (await time() !== was) throw Error("the folder's time moves by itself"); change();
      try { seen[what] = (await until(what, 10_000, async () => await time() !== was)).ms; } catch { throw Error(`the folder's time stands still: ${what}; ${JSON.stringify(seen)}`); }
    };
    sh('mkdir', '-p', home); await act('hold');
    try {
      await press(/^Open menu/); await press(/^Shared folder/); await press(/^Add folder/); await press(/^Open settings$/);
      await press(/^Allow access to manage all files/i); await sleep(700); writeFileSync(join(out, 'folder-allowed.png'), adb('exec-out', 'screencap', '-p')); sh('input', 'keyevent', '4');
      await press(/^DCIM$/); await press(/^probe$/); await see(/^No folders inside/); await sleep(700); writeFileSync(join(out, 'folder-list.png'), adb('exec-out', 'screencap', '-p')); await press(/^Share this folder$/);
      seen.sharedMs = (await until('the folder at the desktop', 15_000, async () => (await state()).shares.length === 1)).ms; writeFileSync(join(out, 'folder-shared.png'), adb('exec-out', 'screencap', '-p'));
      await moves('made', () => sh(`echo x > ${home}/made.txt`)); await moves('saved', () => save('saved-1.jpg')); await moves('savedAgain', () => save('saved-2.jpg'));
      await moves('renamed', () => sh('mv', `${home}/made.txt`, `${home}/named.txt`)); await moves('deleted', () => sh('rm', `${home}/named.txt`));
      const names = (await ask('list')).entries.map(e => `${e.name} ${e.size}`).sort().join(', '); if (names !== 'saved-1.jpg 8, saved-2.jpg 8') throw Error('in the folder: ' + names);
      const at = performance.now(); for (let n = 0; n < 20; n++) await time(); seen.askMs = +((performance.now() - at) / 20).toFixed(1);
      await press(/^Stop sharing$/); await see(/^Stop sharing\?/); await press(/^Stop sharing$/); await until('the end of the sharing', 10_000, async () => !(await state()).shares.length);
    } finally {
      // Back out of whatever is still open: the steps after this one find the picture and the closed menu.
      if (!front()) start();
      for (let n = 0; n < 5 && nodes().some(v => /^(Close menu|Add folder|Stop sharing|Share this folder|Open settings)/.test(v.label)); n++) { sh('input', 'keyevent', '4'); await sleep(900); }
      await act('move');
    }
    return { ...seen, ...await moving('still open', 15_000) };
  },
  // The desktops beside this one, in the session menu. One without a Host cannot be chosen and says why. Once it has one: a
  // question, then its picture; and back the same way.
  async others() {
    if (!since('1.1.68')) return 'from 1.1.68';
    const seen = {}, whole = picture();
    // Pictures for whoever reads the run: one that does not come is noted, and the step goes on.
    const look = name => { try { writeFileSync(join(out, name + '.png'), adbWithin(30_000, 'exec-out', 'screencap', '-p')); } catch (e) { (seen.noPicture ??= []).push(name + ': ' + e.message); } };
    const menu = async () => { await act('hold'); await press(/^Open menu/); await press(/^Another desktop/); };
    const go = async (name, desktop) => {
      const { starts } = await state(); await see(new RegExp('^' + name), 40_000); look('others-' + desktop); await press(new RegExp('^' + name));
      await see(new RegExp('^Connect to ' + name)); look('others-question-' + desktop); await press(/^Disconnect and connect$/); const at = Date.now(); await act('move');
      await until(name + ': session.start at its Host', 20_000, async () => { const s = await state(); return s.desktop === desktop && s.starts > starts; });
      // Its picture has the whole screen as the one before it had: Android's own bars are gone here as well.
      const startMs = Date.now() - at; await moving(name, 20_000, p => p.y === whole.y && p.height === whole.height); return { startMs, movesMs: Date.now() - at };
    };
    try {
      await menu(); const { value: off } = await until('the desktop without a Host', 10_000, () => nodes().find(n => /^Second desktop/.test(n.label)));
      seen.off = off.label; if (off.enabled) throw Error('a desktop without a Host can be chosen: ' + off.label);
      await act('second'); seen.there = await go('Second desktop', 1); await menu(); seen.back = await go('Probe desktop', 0); return seen;
    } catch (e) {
      // Whatever stops it, the steps after it find the first desktop open.
      look('others-stopped'); writeFileSync(join(out, 'others-stopped.txt'), adb('shell', 'dumpsys', 'activity', 'top')); await act('move'); sh('am', 'force-stop', app); start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect(); throw e;
    } finally { await act('secondaway'); }
  },
  async udp() { const { ms } = await until('video on UDP', 15_000, async () => { const s = await state(); return s.path === 'udp' && s.udp.feedbacks > 5; }); return { ms, ...await moving('on UDP', 5000), udp: (await state()).udp }; },
  async loss() {
    const before = (await state()).udp; path('loss', '2%', 'delay', '4ms', '1ms'); const seen = await watch(15_000); path('delay', '0ms'); const after = (await state()).udp;
    const used = Object.fromEntries(['messages', 'datagrams', 'nacks', 'repairs', 'keyframes'].map(k => [k, after[k] - before[k]])); if (!used.nacks) throw Error('nothing was asked again: ' + JSON.stringify(used));
    if (seen.stoodMs > 1500 || seen.unread * 2 > seen.looks) throw Error('the picture stood still: ' + JSON.stringify(seen)); return { ...seen, ...used };
  },
  async blackout() { path('loss', '100%'); await sleep(2500); path('delay', '0ms'); const at = Date.now(); const p = await moving('after a blackout of 2.5 s', 10_000); return { ...p, backAfterMs: Date.now() - at, udp: (await state()).udp }; },
  async home() {
    sh('input', 'keyevent', '3'); await sleep(10_000); const away = await state(); start(); const p = await moving('back from Home', 15_000);
    return { ...p, attachedWhileAway: away.attached, startsWhileAway: away.starts };
  },
  async long() { sh('input', 'keyevent', '3'); await sleep(75_000); const away = await state(); start(); const p = await moving('back after 75 s', 25_000); return { ...p, attachedWhileAway: away.attached }; },
  // What is heard of the desktop over a new size of the picture, in the file the emulator writes its sound into as it plays it (emulator.sh,
  // SOUND): 24 turns of the phone, five seconds apart. Runs only there.
  async sizeSound() {
    const file = process.env.SOUND_FILE; if (!file) return 'only where the sound is recorded';
    for (const set of ['cmd media_session volume --stream 3 --set 15', 'cmd audio set-volume 3 15']) try { sh(...set.split(' ')); } catch { /* one of them is this Android's */ }
    // A quarter of the screen's dots: the emulator draws them on the processor, and its sound broke up by itself beside that (01-02).
    sh('wm', 'size', '540x1200'); sh('wm', 'density', '210'); await sleep(8000);
    // `cmd` is a small program; `settings` starts a whole Java one, which alone leaves gaps in an emulator's sound.
    const turn = async n => { sh('cmd', 'window', 'user-rotation', 'lock', String(n % 2)); };
    sh('settings', 'put', 'system', 'accelerometer_rotation', '0');
    // Both sizes once before: their test pictures are made then.
    for (const n of [1, 2]) { const { sizes } = await state(); await turn(n); await until('the new size', 20_000, async () => (await state()).sizes.length > sizes.length); await sleep(6000); }
    // The file's own clock (bytes) beside this one.
    const clock = [], look = () => clock.push([Date.now(), statSync(file).size]), watch = setInterval(look, 50); look();
    await sleep(15_000); const before = (await state()).sizes.length;
    for (let n = 1; n <= 24; n++) { await turn(n); await sleep(5000); }
    clearInterval(watch); look(); const { sizes } = await state(), mine = sizes.slice(before), wav = readFileSync(file);
    const head = { format: wav.readUInt16LE(20), channels: wav.readUInt16LE(22), rate: wav.readUInt32LE(24), bits: wav.readUInt16LE(34) };
    if (head.rate !== 48000 || head.bits !== 16) throw Error('another sound file: ' + JSON.stringify(head));
    const wide = 2 * head.channels, place = bytes => Math.floor((bytes - 44) / wide), from = place(clock[0][1]), samples = new Int16Array(place(clock.at(-1)[1]) - from);
    for (let i = 0; i < samples.length; i++) samples[i] = wav.readInt16LE(44 + (from + i) * wide);
    // Where in the sound (ms) a moment of this clock lies.
    const at = ms => { const n = Math.max(1, clock.findIndex(([t]) => t >= ms)), [[t0, b0], [t1, b1]] = [clock[n - 1], clock[n]]; return (place(b0 + (b1 - b0) * (ms - t0) / Math.max(1, t1 - t0)) - from) / 48; };
    writeFileSync(join(out, 'heard.s16'), Buffer.from(samples.buffer)); writeFileSync(join(out, 'sizes.json'), JSON.stringify({ head, clock, sizes: mine }));
    const said = { head, soundMs: Math.round(samples.length / 48), tookMs: clock.at(-1)[0] - clock[0][0], ...heard(samples, 0, mine.map(s => at(s.at))) };
    // The emulator writes nothing while it stands still itself: what its sound fell behind this clock by within 1.5 s of each turn, and in a quiet stretch after it.
    said.behindMs = mine.map(s => [Math.round(1500 - at(s.at + 1500) + at(s.at)), Math.round(1500 - at(s.at + 3500) + at(s.at + 2000))]);
    writeFileSync(join(out, 'size-sound.json'), JSON.stringify(said, null, 1)); const { rows, ...sum } = said;
    if (!(sum.level > 60)) throw Error('the recording has no sound: ' + JSON.stringify(sum)); if (mine.length < 24) throw Error(`only ${mine.length} new sizes`);
    sh('wm', 'size', 'reset'); sh('wm', 'density', 'reset'); return sum;
  },
  async rotate() {
    sh('settings', 'put', 'system', 'accelerometer_rotation', '0'); const seen = [];
    for (const r of ['1', '0']) { sh('settings', 'put', 'system', 'user_rotation', r); const wide = r === '1';
      // The whole picture in the new direction, as large as the screen lets it be.
      seen.push({ ...await moving('rotation ' + r, 15_000, p => (p.width > p.height) === wide && (p.screen[0] > p.screen[1]) === wide && Math.max(p.width, p.height) > Math.max(...p.screen) * 0.85), source: (await state()).source }); }
    return seen;
  },
  async screenOff() { sh('input', 'keyevent', '223'); await sleep(8000); sh('input', 'keyevent', '224'); await sleep(500); sh('wm', 'dismiss-keyguard'); return moving('screen on again', 15_000); },
  // The session goes on after both: no second session.start at the Host.
  async cut() { const { starts } = await state(); await act('cut'); await sleep(300); const p = await moving('after a cut', 15_000); if ((await state()).starts !== starts) throw Error('a new session instead of the same one'); return p; },
  async outage() {
    const { starts, frames } = await state(); await act('refuse'); await act('cut'); await sleep(6000); await act('accept'); const at = Date.now();
    const p = await moving('after 6 s without a server', 25_000, () => true, 25_000); const after = await state();
    if (after.starts !== starts && since('1.1.51')) throw Error('a new session instead of the same one'); return { ...p, backAfterMs: Date.now() - at, sameSession: after.starts === starts, frames: after.frames - frames };
  },
  // Wi-Fi goes, the desktop goes on over mobile data, and Wi-Fi comes back (mobile data then rests after its own while).
  async handover() {
    const { starts } = await state(), seen = {}, wifi = async on => {
      sh('svc', 'wifi', on ? 'enable' : 'disable'); const w = await watch(on ? 45_000 : 12_000);
      return { stoodMs: w.stoodMs, looks: w.looks, unread: w.unread, over: network(), path: (await state()).path };
    };
    try { seen.withoutWifi = await wifi(false); } finally { seen.wifiAgain = await wifi(true); }
    // Up to 1.1.67 the app connects anew over the network that is left; from 1.1.68 on the same session goes on.
    const p = await moving('after both', 15_000), same = (await state()).starts === starts; if (!same && since('1.1.68')) throw Error('a new session instead of the same one: ' + JSON.stringify(seen));
    if (Math.max(seen.withoutWifi.stoodMs, seen.wifiAgain.stoodMs) > 5000) throw Error('the picture stood still: ' + JSON.stringify(seen)); return { same, ...seen, ...p };
  },
  // restart-resume-v1: the server is told to stop, and another one starts 3 s later.
  async serverRestart() {
    const { starts } = await state(), from = Date.now(); await act('restart'); await sleep(1000); const p = await moving('after a restart of the server', 25_000, () => true, 25_000), after = await state();
    if (after.starts !== starts) throw Error('a new session instead of the same one: ' + JSON.stringify(after.restarts)); const udp = await until('video on UDP again', 10_000, async () => { const s = await state(); return s.path === 'udp' && s.udp.feedbacks > after.udp.feedbacks; });
    return { ...p, backAfterMs: Date.now() - from, udpMs: udp.ms, restart: after.restarts.at(-1) };
  },
  async crash() {
    sh('am', 'crash', app); await until('the app to end', 10_000, () => !running()); await sleep(1500); start(); await see(/^Sign in$/, 40_000); await signIn();
    const { value: next } = await see(/Probe desktop|^Sign out and sign in$/, 30_000), asked = /^Sign out/.test(next.label); if (asked) { tap(next.x, next.y); await see(/Probe desktop/, 30_000); }
    if (asked && since('1.1.51')) throw Error('asked about the sign-in of its own earlier run');
    if (!since('1.1.51') || Number(device.api) < 30) return { asked };
    const { value } = await until('the reason of the earlier end', 30_000, async () => (await (await fetch(control + '/events')).json()).find(e => e.event === 'appStarted' && e.values?.endReason !== undefined)); return { asked, ...value.values };
  },
  // The connection begins where no UDP goes through (a company's Wi-Fi can be like that) and the phone leaves that network: the next one is
  // asked anew, and the picture comes over UDP there, in the same session.
  async udpLater() {
    if (!since('1.1.68')) return 'from 1.1.68';
    path('loss', '100%'); try { await connect(); await sleep(6000); if ((await state()).path === 'udp') throw Error('UDP went through'); } finally { path('delay', '0ms'); }
    const { starts } = await state(); sh('svc', 'wifi', 'disable');
    try {
      const { ms } = await until('video on UDP over the next network', 20_000, async () => { const s = await state(); return s.path === 'udp' && s.udp.feedbacks > 5; }), over = network();
      const p = await moving('on UDP', 8000); if ((await state()).starts !== starts) throw Error('a new session instead of the same one'); return { ms, over, ...p };
    } finally { sh('svc', 'wifi', 'enable'); await until('Wi-Fi again', 60_000, () => network() === 'WIFI').catch(() => null); }
  },
  // system-keys-v1: a real keyboard as Android sees it. What is typed reaches the desktop key by key; from Android 16 QPR2 (36.1) on Alt+Tab and
  // the Windows key too, while the desktop has the keyboard, and Android has them back once the app let go of it (Ctrl+Alt+Shift+F12). Before
  // that Alt+Tab and the Windows key are Android's. The volume keys are always the phone's, and so is Win+H (Android's own way home, also
  // while an app has the keyboard; 36.1 and 37.0, 12-31).
  async keyboard() {
    if (!since('1.1.78') && !only) return 'from 1.1.78'; if (!canPlug()) return 'Android has no such command before 12';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); await act('pointer');
    const full = Number(sh('getprop', 'ro.build.version.sdk_full').trim()) || Number(device.api), own = full >= 36.1, seen = { full, own }; let board = null, touch;
    const K = { esc: 1, tab: 15, w: 17, e: 18, r: 19, i: 23, ctrl: 29, a: 30, s: 31, d: 32, l: 38, shift: 42, c: 46, v: 47, n: 49, alt: 56, space: 57, f4: 62, f12: 88, left: 105, volume: 114, hangeul: 122, hanja: 123, win: 125 };
    const keys = async before => { const s = await state(), n = (s.inputs.key ?? 0) - before; return n ? s.text.filter(m => m.event === 'key').slice(-n).map(m => (m.down ? '+' : '-') + m.vk.toString(16).toUpperCase()).join(' ') : ''; };
    const press = names => board.send(...names.flatMap(n => [[1, K[n], 1], 60]), ...[...names].reverse().flatMap(n => [[1, K[n], 0], 60]));
    // What Android opened over the app goes away first: its notifications, or its list of apps, which stays in front of an app that is started.
    const back = async () => { if (!front()) { sh('cmd', 'statusbar', 'collapse'); await sleep(1000); } if (!front()) { sh('input', 'keyevent', 'KEYCODE_HOME'); await sleep(1000); } start(); await until('the app in front again', 10_000, front); await sleep(1500); await touch(); };
    // One chord: exactly these keys at the desktop, nothing more of it half a second later, and the app still in front.
    const chord = async (expected, ...names) => {
      const before = (await state()).inputs.key ?? 0; await press(names);
      if (expected) await until(names.join('+'), 5000, async () => (await keys(before)).length >= expected.length).catch(() => null);
      await sleep(500); const heard = await keys(before), here = front();
      if (heard !== expected || !here) throw Error(`${names.join('+')} came as "${heard}", not "${expected}"${here ? '' : '; the app is not in front any more'}`); return heard;
    };
    try {
      start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect();
      const p = picture(); if (!p) throw Error('no picture');
      board = await plug('Multitap keyboard', Array.from({ length: 127 }, (_, i) => i + 1), {}); await sleep(1000);
      touch = () => hears('button', 2, async () => tap(Math.round(p.x + p.width / 2), Math.round(p.y + p.height / 2))); await touch();
      seen.typed = {}; const plain = [['+41 -41', 'a'], ['+A0 +57 -57 -A0', 'shift', 'w'], ['+A2 +43 -43 -A2', 'ctrl', 'c'], ['+15 -15', 'hangeul'], ['+19 -19', 'hanja'], ['+A4 +73 -73 -A4', 'alt', 'f4'], ['+A2 +1B -1B -A2', 'ctrl', 'esc'], ['', 'volume']];
      const system = [['+A4 +9 -9 -A4', 'alt', 'tab'], ['+5B -5B', 'win'], ['+5B +9 -9 -5B', 'win', 'tab'], ['+5B +44 -44 -5B', 'win', 'd'], ['+5B +45 -45 -5B', 'win', 'e'], ['+5B +52 -52 -5B', 'win', 'r'], ['+5B +49 -49 -5B', 'win', 'i'], ['+5B +56 -56 -5B', 'win', 'v'], ['+5B +4E -4E -5B', 'win', 'n'], ['+5B +4C -4C -5B', 'win', 'l'], ['+5B +20 -20 -5B', 'win', 'space'], ['+5B +25 -25 -5B', 'win', 'left'], ['+5B +A0 +53 -53 -A0 -5B', 'win', 'shift', 's']];
      // All of them, also after one that did not arrive as typed.
      const wrong = [];
      for (const [expected, ...names] of [...plain, ...own ? system : []]) try { seen.typed[names.join('+')] = await chord(expected, ...names); } catch (e) { wrong.push(e.message); if (!front()) await back(); }
      if (wrong.length) throw Error(wrong.join(' | '));
      // Let go: nothing of the keyboard reaches the desktop until it is touched again.
      const { stops, starts } = await state(); await press(['ctrl', 'alt', 'shift', 'f12']); await sleep(800); await chord('', 'a');
      const before = (await state()).inputs.key ?? 0; // Win+N, which the desktop got above, is Android's notifications again.
      await press(own ? ['win', 'n'] : ['alt', 'tab']); if (own) await until('the notifications', 10_000, () => !front()).catch(() => null); await sleep(1500); // (a slow machine opened them later than 1.5 s, 12-31)
      seen.afterLettingGo = { appInFront: front(), heard: await keys(before) };
      if (seen.afterLettingGo.heard) throw Error('the desktop still got keys after the app let go of the keyboard: ' + seen.afterLettingGo.heard);
      if (own && seen.afterLettingGo.appInFront) throw Error('Win+N did nothing on Android after the app let go of the keyboard: the keys are not Android\'s again');
      await back(); seen.again = await chord('+41 -41', 'a'); if (own) await chord('+A4 +9 -9 -A4', 'alt', 'tab');
      const end = await state(); if (end.stops !== stops || end.starts !== starts) throw Error('the stream did not go on: ' + JSON.stringify({ stops: end.stops - stops, starts: end.starts - starts }));
      return seen;
    } finally { await board?.unplug().catch(() => null); }
  },
  // keys-first-v1: a real keyboard in a game. Android gives every key to the phone's keyboard app first, and one that makes Hangul of letters keeps
  // them (key-eater here does; its own words are in the system's log): the desktop has to get every key all the same, on an ordinary desktop, while a
  // program holds the mouse, with keys held together as a game's are, and while the app's own on-screen keyboard is open. In the app itself, before
  // a desktop is open and after it is left, the letters go to the keyboard app as ever.
  async gameKeys() {
    if (!since('1.1.79') && !only) return 'from 1.1.79'; if (!canPlug()) return 'Android has no such command before 12';
    const eater = 'me.totb.keyeater/.KeyEater', kept = () => sh('logcat', '-d', '-s', 'KeyEater:I').split('\n').filter(l => /kept KEYCODE_/.test(l)).length;
    adb('install', '-r', process.env.KEY_EATER); const usual = sh('settings', 'get', 'secure', 'default_input_method').trim();
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); await act('pointer');
    const K = { esc: 1, 1: 2, 4: 5, q: 16, w: 17, e: 18, r: 19, ctrl: 29, a: 30, s: 31, d: 32, shift: 42, space: 57, f1: 59, up: 103, left: 105, hangeul: 122 }, seen = {}, wrong = []; let board = null, mouse = null;
    // What the desktop got: a key held down is said again and again, once is enough here.
    const heard = async before => { const s = await state(), n = (s.inputs.key ?? 0) - before.key, t = (s.inputs.text ?? 0) - before.text;
      const rows = s.text.slice(-(n + t) || s.text.length).filter(() => n + t).map(m => m.event === 'text' ? `text${m.text.length}` : (m.down ? '+' : '-') + m.vk.toString(16).toUpperCase()); return rows.filter((r, i) => r !== rows[i - 1]).join(' '); };
    const now = async () => { const s = await state(); return { key: s.inputs.key ?? 0, text: s.inputs.text ?? 0 }; };
    const down = n => [1, K[n], 1], lift = n => [1, K[n], 0], one = n => [down(n), 60, lift(n), 60];
    const says = async (what, expected, ...steps) => { const before = await now(), had = kept(); await board.send(...steps, 300); await until(what, 3000, async () => (await heard(before)).length >= expected.length).catch(() => null); await sleep(300);
      const got = await heard(before); seen[what] = got; const ate = kept() - had; if (got !== expected || ate) wrong.push(`${what}: "${got}", not "${expected}"${ate ? `; the keyboard app kept ${ate}` : ''}`); };
    // As in a game: one key held with another, a run with Shift, a jump on the way.
    const play = [down('w'), 700, down('d'), 200, lift('d'), 60, down('shift'), 60, down('space'), 80, lift('space'), 60, lift('shift'), 60, lift('w'), 60, ...['1', '4', 'q', 'e', 'r'].flatMap(one), ...['up', 'left', 'f1', 'esc'].flatMap(one), down('ctrl'), 60, ...one('a'), lift('ctrl')];
    const played = '+57 +44 -44 +A0 +20 -20 -A0 -57 +31 -31 +34 -34 +51 -51 +45 -45 +52 -52 +26 -26 +25 -25 +70 -70 +1B -1B +A2 +41 -41 -A2';
    try {
      start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000);
      sh('ime', 'enable', eater); sh('ime', 'set', eater); await sleep(1500); seen.keyboardApp = sh('settings', 'get', 'secure', 'default_input_method').trim(); board = await plug('Multitap keyboard', Array.from({ length: 248 }, (_, i) => i + 1), {}); await sleep(1000);
      let had = kept(); await board.send(...one('a'), ...one('s'), 500); seen.keptInTheApp = kept() - had; await connect();
      const p = picture(); if (!p) throw Error('no picture'); const middle = [Math.round(p.x + p.width / 2), Math.round(p.y + p.height / 2)];
      await says('before any touch', '+57 -57 +41 -41', ...one('w'), ...one('a')); await hears('button', 2, async () => tap(...middle));
      await says('desktop', played, ...play);
      // Every key there is, one after the other (keys.mjs): down and up, as the key it is. What Android keeps for itself is asked for only where it can be had.
      const full = Number(sh('getprop', 'ro.build.version.sdk_full').trim()) || Number(device.api), told = m => `${m.vk.toString(16).toUpperCase()}${m.extended ? '*' : ''}${m.scan ? ':' + m.scan.toString(16).toUpperCase() : ''}`, bad = [];
      const pressed = async linux => { const before = (await state()).inputs.key ?? 0; await board.send([1, linux, 1], 50, [1, linux, 0], 30); await until('a key', 1500, async () => ((await state()).inputs.key ?? 0) >= before + 2).catch(() => null);
        const s = await state(), n = (s.inputs.key ?? 0) - before; return n ? s.text.filter(m => m.event === 'key').slice(-n).map(m => (m.down ? '+' : '-') + told(m)).join(' ') : ''; };
      const right = async (key, name = key.name) => { const got = await pressed(key.linux), want = `+${told(key)} -${told(key)}`; if (got !== want) bad.push(`${name} (${key.linux}): "${got}", not "${want}"`); if (!front()) { bad.push(name + ' took the app away'); sh('cmd', 'statusbar', 'collapse'); start(); await sleep(2000); tap(...middle); await sleep(500); } };
      for (const key of everyKey) if (!key.android || full >= 36.1) await right(key); if (await pressed(58) === '') bad.push('Caps Lock again');
      // The keypad: what it means goes by the keyboard's own NumLock, whichever way that stands now, and by the other one after the key.
      const five = keypad.find(k => k.linux === 76); let on = (await pressed(76)).startsWith(`+${five.digit.toString(16)}`); seen.numLockAtFirst = on;
      for (let turn = 0; turn < 2; turn++) { for (const k of keypad) await right({ linux: k.linux, vk: on ? k.digit : k.without }, `${k.name}, NumLock ${on ? 'on' : 'off'}`); await right(numLock); on = !on; }
      seen.everyKey = everyKey.length; if (bad.length) { seen.bad = bad; wrong.push(`${bad.length} of all keys: ${bad.slice(0, 12).join('; ')}`); }
      // Two and three together that Android may keep for itself (a jump while creeping, the language keys): which of them, is in the result.
      seen.together = {}; for (const [name, ...names] of [['Ctrl+Space', 'ctrl', 'space'], ['Shift+Space', 'shift', 'space'], ['Ctrl+Shift+Space', 'ctrl', 'shift', 'space'], ['Ctrl+W', 'ctrl', 'w'], ['Shift+W+Space', 'shift', 'w', 'space'], ['Ctrl+Esc', 'ctrl', 'esc']]) {
        const before = await now(); await board.send(...names.flatMap(n => [down(n), 60]), ...[...names].reverse().flatMap(n => [lift(n), 60]), 400); seen.together[name] = await heard(before); }
      if (seen.together['Shift+Space'] !== '+A0 +20 -20 -A0' || seen.together['Shift+W+Space'] !== '+A0 +57 +20 -20 -57 -A0' || seen.together['Ctrl+W'] !== '+A2 +57 -57 -A2') wrong.push('together: ' + JSON.stringify(seen.together));
      mouse = await plug('Multitap mouse', [272, 273, 274], { rel: [0, 1, 6, 8] }); await hears('move', 1, () => mouse.send(...Array(10).fill([[2, 0, 1, 2, 1, 4], 50]).flat(), 300));
      await act('game'); await sleep(500); await mouse.send(...Array(5).fill([[2, 0, 2, 2, 1, 0], 50]).flat(), 300); await until('the mouse held for the game', 8000, async () => (await state()).pointer?.composes?.at(-1)?.on === true);
      await says('game', played, ...play); await says('game, 한/영', '+15 -15 +57 -57', ...one('hangeul'), ...one('w'));
      await act('desktop'); await until('the mouse given back', 8000, async () => (await state()).pointer?.composes?.at(-1)?.on === false); await mouse.unplug(); mouse = null;
      // The app's own on-screen keyboard: a real one goes on as it was.
      await act('hold'); await sleep(1500); const names = nodes().filter(n => n.label), button = names.find(n => /^(Show |Open )?(the )?keyboard$/i.test(n.label)); seen.buttons = names.map(n => n.label).slice(0, 20);
      if (button) { tap(button.x, button.y); await sleep(2000); seen.open = keyboardShown(); writeFileSync(join(out, 'game-keys-field.png'), adb('exec-out', 'screencap', '-p')); await says('with the on-screen keyboard open', played, ...play); }
      had = kept(); const { starts, stops } = await state(); if (wrong.length) throw Error(wrong.join(' | ')); return { ...seen, starts, stops };
    } finally {
      await act('move').catch(() => null); await act('nopointer').catch(() => null); await mouse?.unplug().catch(() => null); await board?.unplug().catch(() => null); seen.log = sh('logcat', '-d', '-s', 'KeyEater:I').split('\n').filter(l => /kept/.test(l)).slice(-3); say('     gameKeys', JSON.stringify(seen));
      sh('ime', 'set', usual); sh('ime', 'disable', eater); adb('uninstall', 'me.totb.keyeater');
    }
  },
  // Everything a game wants of a mouse, on the desktop and under a game that takes the mouse: five buttons, two together in any order (one
  // report after the other, as a hand does it), a wheel that is turned fast (a notch is a notch), and every count of its movement; where the
  // game shows its cursor (a menu) the pointer goes on from there; a key is held and the mouse is moved meanwhile; a second mouse that is
  // moved lets go of nothing the first one holds, and one that is pulled out in a press lets go of it.
  async gameMouse() {
    if (!since('1.1.79') && !only) return 'from 1.1.79'; if (!canPlug()) return 'Android has no such command before 12';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); await act('pointer');
    const B = { left: 272, right: 273, middle: 274, x1: 275, x2: 276 }, seen = {}, wrong = [], all = { rel: [0, 1, 6, 8] }; let mouse = null, other = null, board = null;
    const composed = async () => (await state()).pointer?.composes?.at(-1)?.on, taken = (on, why) => until(`the mouse ${on ? 'held' : 'given back'} ${why}`, 8000, async () => (await composed()) === on);
    const counts = async () => { const s = await state(); return { x: s.pointer.relative.x, y: s.pointer.relative.y, places: s.inputs.move ?? 0, wheel: s.wheel.y / 120, side: s.wheel.x / 120 }; };
    const check = (what, got, want) => { seen[what] = got; if (JSON.stringify(got) !== JSON.stringify(want)) wrong.push(`${what}: ${JSON.stringify(got)}, not ${JSON.stringify(want)}`); };
    // From Android 13 on a captured mouse says its own counts; before, Android's acceleration is in them.
    const plain = Number(device.api) >= 33;
    const both = async where => {
      for (const [name, key] of Object.entries(B)) { check(`${where}, ${name}`, await buttons(() => mouse.send([1, key, 1], 80, [1, key, 0], 200)), `${name} down, ${name} up`); if (wrong.at(-1)?.startsWith(`${where}, ${name}:`)) throw Error(`${wrong.at(-1)}; Android gave out ${JSON.stringify(givenKeys())}, in front: ${front()}`); }
      // Aim with the right button, fire with the left one, both ways of letting go; then both within two reports, moving on.
      check(`${where}, right held, left`, await buttons(() => mouse.send([1, B.right, 1], 60, [2, 0, 3], [1, B.left, 1], 60, [1, B.left, 0], 60, [2, 0, 3], [1, B.right, 0], 200)), 'right down, left down, left up, right up');
      check(`${where}, right goes first`, await buttons(() => mouse.send([1, B.right, 1], 60, [1, B.left, 1], 60, [1, B.right, 0], 60, [1, B.left, 0], 200)), 'right down, left down, right up, left up');
      check(`${where}, at once`, await buttons(() => mouse.quick(1, [2, 0, 1], [1, B.right, 1], [2, 0, 1], [1, B.left, 1], [2, 0, 1], [2, 0, 1])), 'right down, left down');
      check(`${where}, let go at once`, await buttons(() => mouse.quick(1, [2, 0, 1], [1, B.left, 0], [2, 0, 1], [1, B.right, 0], [2, 0, 1])), 'left up, right up');
      for (const [name, gap] of [['slow', 400], ['fast', 12]]) for (const way of [-1, 1]) {
        const was = await counts(); await mouse.quick(gap, ...Array(name === 'slow' ? 3 : 12).fill([2, 8, way])); await sleep(500);
        const got = Math.round(((await counts()).wheel - was.wheel) * 100) / 100, want = way * (name === 'slow' ? 3 : 12);
        if (plain) check(`${where}, ${name} wheel ${way < 0 ? 'back' : 'on'}`, got, want); else seen[`${where}, ${name} wheel ${way < 0 ? 'back' : 'on'}`] = got;
      }
    };
    try {
      start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect();
      mouse = await plug('Multitap mouse', Object.values(B), all); await hears('move', 1, () => mouse.send(...Array(10).fill([[2, 0, 1, 2, 1, 4], 50]).flat(), 300));
      await both('desktop');
      await act('game'); await sleep(500); await mouse.send(...Array(5).fill([[2, 0, 2], 50]).flat(), 300); await taken(true, 'for the game');
      await both('game');
      // 400 reports, 2 ms apart, there and back by other ways: none may be lost or counted twice.
      // Only reports Android itself says it lost before any app saw them (its reader was too slow: "input event buffer overrun") are made once more, and the
      // result keeps both (API 34, 53097554198: 43 of 400 gone with that word at that moment).
      let was, now; const swift = async () => { was = await counts(); await mouse.quick(2, ...Array(400).fill([2, 0, 7, 2, 1, -3])); await sleep(500); now = await counts(); return [now.x - was.x, now.y - was.y]; };
      const overruns = () => sh('logcat', '-d', '-s', 'InputReader:I').split('\n').filter(l => /buffer overrun for device Multitap mouse/.test(l)).length, before = overruns();
      seen.counts = await swift(); if (plain && String(seen.counts) !== '2800,-1200' && overruns() > before) { seen.lostByAndroid = seen.counts; seen.counts = await swift(); }
      if (plain) check('every count', seen.counts, [2800, -1200]); check('no place meanwhile', now.places - was.places, 0);
      was = await counts(); await mouse.quick(1, ...Array(300).fill([2, 0, -1]), ...Array(300).fill([2, 1, 1])); await sleep(500); now = await counts(); if (plain) check('single counts', [now.x - was.x, now.y - was.y], [-300, 300]);
      // Runs forward with W and turns meanwhile, shooting.
      board = await plug('Multitap keyboard', Array.from({ length: 248 }, (_, i) => i + 1), {}); await sleep(1000); if (!(await composed())) { await mouse.send(...Array(5).fill([[2, 0, 2], 50]).flat(), 300); await taken(true, 'after the keyboard came'); }
      was = await counts(); const keysBefore = (await state()).inputs.key ?? 0;
      check('W, the mouse and the left button together', await buttons(async () => { await board.send([1, 17, 1], 100); await mouse.quick(4, ...Array(100).fill([2, 0, 2])); await mouse.send([1, B.left, 1], 40, [2, 0, 5], 40, [1, B.left, 0]); await board.send([1, 17, 0], 100); }), 'left down, left up');
      now = await counts(); if (plain) check('turned meanwhile', now.x - was.x, 205);
      { const s = await state(), n = (s.inputs.key ?? 0) - keysBefore, rows = s.text.filter(m => m.event === 'key').slice(-n).map(m => (m.down ? '+' : '-') + m.vk.toString(16)); check('W meanwhile', rows.filter((r, i) => r !== rows[i - 1]).join(' '), '+57 -57'); }
      // The game opens a menu: its cursor is a quarter from the left and three quarters down (host.mjs), and the pointer goes on from there.
      await act('desktop'); await taken(false, 'for the menu'); const [place] = await hears('move', 1, () => mouse.send([2, 0, 1], 300));
      seen.menu = [place.x, place.y].map(v => +v.toFixed(3)); if (Math.abs(place.x - 0.25) > 0.03 || Math.abs(place.y - 0.75) > 0.03) wrong.push('the pointer goes on at ' + seen.menu + ' and not where the game showed its cursor (0.25, 0.75)');
      // Two mice, on the desktop and under the game.
      other = await plug('Multitap second mouse', Object.values(B), all);
      for (const where of ['desktop', 'game']) {
        if (where === 'game') { await act('game'); await sleep(500); await mouse.send(...Array(5).fill([[2, 0, 2], 50]).flat(), 300); await taken(true, 'the second time'); }
        check(`${where}, the other mouse is moved in a press`, await buttons(async () => { await mouse.send([1, B.left, 1], 100); await other.send(...Array(5).fill([[2, 0, 2], 30]).flat(), 200); }), 'left down');
        check(`${where}, let go of after it`, await buttons(() => mouse.send([1, B.left, 0], 200)), 'left up');
      }
      check('pulled out in a press', await buttons(async () => { await mouse.send([1, B.right, 1], 200); await mouse.unplug(); mouse = null; await sleep(1500); }), 'right down, right up');
      was = await counts(); await other.send(...Array(5).fill([[2, 0, 4], 30]).flat(), 300); now = await counts(); if (plain) check('the other one goes on', now.x - was.x, 20);
      if (wrong.length) throw Error(wrong.join(' | ')); return seen;
    } finally {
      await act('move').catch(() => null); await act('nopointer').catch(() => null); for (const one of [mouse, other, board]) await one?.unplug().catch(() => null); say('     gameMouse', JSON.stringify(seen));
    }
  },
  // pointer-hold-v1 on a desktop that has a mouse of its own (host.mjs says what a program there does with the pointer, as the Host does):
  // nothing is turned on in the app. The Host is asked to hold the pointer at the mouse's first event and never by a finger; while a program
  // takes places the mouse says places; while one takes movement (a game that hides its cursor) the app has Android's pointer by itself, once
  // the mouse is used and the Host's word still stands (a program that only hides its cursor while it is typed in shows it then), and
  // the mouse says movement, its buttons and wheel without a place; Back gives the pointer back until the next press on the picture; a
  // touchpad under the capture moves too, or is left an ordinary pointer. The app's records of it are read from the server at the end.
  // What a real game does with that mouse is not seen here.
  async heldMouse() {
    if (!since('1.1.76') && !only) return 'from 1.1.76'; if (!canPlug()) return 'Android has no such command before 12';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); await act('pointer');
    const seen = {}, held = async () => (await state()).pointer ?? {}, said = async what => `${what}: ${JSON.stringify(await held())}; Android gave out: ${given()}`;
    // The app says whether it has Android's pointer by asking for the cursor in the picture (on) or not (off).
    const taken = (on, why) => until(`cursor.compose ${on} ${why}`, 8000, async () => (await held()).composes?.at(-1)?.on === on).catch(async e => { throw Error(await said(e.message)); });
    const stroke = (dx, dy, n = 10) => Array(n).fill([[2, 0, dx, 2, 1, dy], 50]).flat(), press = key => [[1, key, 1], 80, [1, key, 0], 300];
    const counts = async () => { const s = await state(); return { places: s.inputs.move ?? 0, movement: s.pointer.relative.count, x: s.pointer.relative.x, y: s.pointer.relative.y, wheel: s.wheel.y }; };
    let mouse = null, pad = null;
    try {
      start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect();
      const p = picture(); if (!p) throw Error('no picture');
      if (!(await held()).negotiated) throw Error(await said('pointer-hold-v1 was not asked for, or not given'));
      // A finger asks for nothing.
      tap(Math.round(p.x + p.width * 3 / 4), Math.round(p.y + p.height / 4)); await sleep(2000);
      if ((await held()).holds.length) throw Error(await said('the Host was asked to hold the pointer without a mouse'));
      mouse = await plug('Multitap mouse', [272, 273, 274], { rel: [0, 1, 6, 8] });
      // A program that takes places: the mouse is an ordinary pointer.
      seen.places = (await hears('move', 1, () => mouse.send(...stroke(0, 4), 300))).map(m => [m.x, m.y]);
      await until('the Host asked to hold the pointer', 5000, async () => (await held()).holds.length > 0).catch(async e => { throw Error(await said(e.message)); });
      seen.click = await click('left', () => mouse.send(...press(272)));
      let was = await counts(); if (was.movement) throw Error(await said('movement before any program took it'));
      // A program hides the cursor and takes movement: the app takes Android's pointer, and nothing is asked of the person.
      await act('game'); await sleep(1500);
      if ((await held()).composes.some(c => c.on)) throw Error(await said('Android\'s pointer was taken on the Host\'s word alone, before the mouse was used'));
      await mouse.send(...stroke(2, 0, 3), 50); seen.takenMs = (await taken(true, 'after the program took movement and the mouse moved')).ms; was = await counts();
      await mouse.send(...stroke(3, -2, 20), 400); let now = await counts();
      seen.movement = { reports: now.movement - was.movement, x: now.x - was.x, y: now.y - was.y, placesMeanwhile: now.places - was.places };
      if (!(seen.movement.x > 0 && seen.movement.y < 0)) throw Error(await said('60 right and 40 up came as ' + JSON.stringify(seen.movement)));
      if (seen.movement.placesMeanwhile) throw Error(await said(`${seen.movement.placesMeanwhile} places while the program took movement`));
      for (const [button, key] of [['left', 272], ['right', 273]]) {
        const [first, last] = await hears('button', 2, () => mouse.send(...press(key))), heard = JSON.stringify([first, last]);
        if (first.button !== button || last.button !== button || !first.down || last.down) throw Error(`not one ${button} click under the capture: ${heard}`);
        if ('x' in first || 'x' in last) throw Error(`a ${button} click with a place under the capture: ${heard}`);
      }
      was = await counts(); await mouse.send(...Array(3).fill([[2, 8, -1], 400]).flat(), 500); seen.threeNotches = +(((await counts()).wheel - was.wheel) / 120).toFixed(2);
      if (seen.threeNotches !== -3) throw Error(await said('three notches towards the person under the capture came as ' + seen.threeNotches));
      // The program shows its cursor again: the pointer is Android's, and places go from its next movement.
      await act('desktop'); seen.givenBackMs = (await taken(false, 'after the program showed its cursor')).ms; was = await counts();
      seen.placesAgain = (await hears('move', 1, () => mouse.send(...stroke(0, -4), 300))).map(m => [m.x, m.y]);
      seen.clickAgain = await click('left', () => mouse.send(...press(272)));
      now = await counts(); if (now.movement !== was.movement) throw Error(await said(`${now.movement - was.movement} movements while the program took places`));
      // Taken again, and Back: the pointer is Android's until the next press on the picture, and the stream goes on.
      await act('game'); await mouse.send(...stroke(2, 0, 3), 50); await taken(true, 'the second time');
      // A button that is held as the program shows its cursor again is still the one press: one down, one up.
      if (since('1.1.77')) {
        seen.heldAcross = await buttons(async () => { await mouse.send([1, 273, 1], 200); await act('desktop'); await taken(false, 'with a button held'); await mouse.send(...stroke(4, 0), 200, [1, 273, 0], 200); });
        if (seen.heldAcross !== 'right down, right up') throw Error(await said('the right button held across the change came as: ' + seen.heldAcross));
        await act('game'); await mouse.send(...stroke(2, 0, 3), 50); await taken(true, 'the third time');
      }
      const { stops, starts } = await state();
      sh('input', 'keyevent', '4'); seen.backMs = (await taken(false, 'after Back')).ms;
      seen.afterBack = (await hears('move', 1, () => mouse.send(...stroke(0, 4), 300))).length; await sleep(3000);
      if ((await held()).composes.at(-1).on) throw Error(await said('taken again after Back without a press'));
      const [first, last] = await hears('button', 2, () => mouse.send(...press(272)));
      if (first.button !== 'left' || last.button !== 'left' || !first.down || last.down) throw Error('the press after Back did not reach the desktop as one click: ' + JSON.stringify([first, last]));
      // Whether its release came before or after Android gave the pointer is Android's: with a place, or without.
      seen.pressAfterBack = { downPlaced: 'x' in first, upPlaced: 'x' in last }; seen.takenByPressMs = (await taken(true, 'after the press on the picture')).ms;
      const end = await state(); if (end.stops !== stops || end.starts !== starts) throw Error('Back ended the stream: ' + JSON.stringify({ stops: end.stops - stops, starts: end.starts - starts }));
      await act('desktop'); await taken(false, 'at the end of the mouse');
      // A touchpad (a keyboard cover's): under the capture it says where its fingers are, and the app makes movement of that. Where Android
      // does not say how large the pad is, the app gives the pointer back and the pad goes on with places. Which of the two it was is in the
      // result; a pad that moves nothing is the failure.
      await mouse.unplug(); mouse = null; pad = await plug('Multitap touchpad', ...PAD);
      const finger = () => [down(1, [0, -4]), 60, ...slide(1, [0, -4], [0, 4], 200), 100, up(1), 300];
      await hears('move', 1, () => pad.send(...finger(), ...finger(), ...finger(), 200));
      await act('game'); await pad.send(...finger(), 100); await taken(true, 'with the touchpad'); was = await counts();
      await pad.send(...finger(), ...finger(), ...finger(), 400); now = await counts();
      seen.touchpad = { movement: now.movement - was.movement, y: now.y - was.y, places: now.places - was.places, stillTaken: (await held()).composes.at(-1).on };
      if (seen.touchpad.movement ? !(seen.touchpad.y > 0) || seen.touchpad.places > 0 : !seen.touchpad.places || seen.touchpad.stillTaken) throw Error(await said('the touchpad under the capture: ' + JSON.stringify(seen.touchpad)));
      await act('desktop'); await taken(false, 'at the end');
      seen.asked = (await held()).holds.map(h => h.on); seen.composes = (await held()).composes.map(c => c.on);
      if (seen.asked.length !== 1 || !seen.asked[0]) throw Error(await said('not asked exactly once, to hold'));
      // What the server has of it (connection steps 38 asked, 39 the Host's word, 40 Android's answer; the reason without its hundreds).
      const rows = async () => (await (await fetch(control + '/events')).json()).filter(e => e.event === 'brokerRequest' && e.values?.stage >= 38 && e.values?.stage <= 40).map(e => [e.values.stage, e.values.ok, (e.values.error ?? 0) % 100]);
      const has = (all, stage, ok, reason) => all.some(r => r[0] === stage && r[1] === ok && r[2] === reason);
      await until('the records of it at the server', 30_000, async () => { const all = await rows(); return has(all, 38, true, 0) && has(all, 39, true, 1) && has(all, 39, true, 3) && has(all, 40, true, 0); })
        .catch(async e => { throw Error(`${e.message}; the server has ${JSON.stringify(await rows())}`); });
      seen.records = await rows();
    } finally { await mouse?.unplug(); await pad?.unplug(); await act('nopointer'); }
    return seen;
  },
  // pointer-keep-v1: Android brings its bars when a mouse rests half a second at the very edge of the screen, and no app can refuse that. The
  // app keeps the pointer and moves one of its own: a mouse at each of the four edges brings nothing, a finger from the edge still brings
  // the bars (and shows that this step sees them), the pointer goes as far as Android's own did, and the app's own buttons and questions are
  // used with it. The desktop's cursor is drawn by the app here (host.mjs, `pointer`) and the screen has a camera cutout, where Android can
  // make one up: the cursor reaches the desktop's last row and column on every side, and no arrow of the phone's shows, beside the picture
  // neither. An app before 1.1.77 fails here, at the end: with the bars that came, and with how far Android's own pointer went.
  // A touchpad the same from Android 17 on, where Android goes on reading it for an app that has the pointer: at each edge, and then what it
  // does in the picture. An app before 1.1.87 fails there (asked for by name), with the bars that came. Before 17 the pointer is Android's.
  async edges() {
    if (!since('1.1.77') && !only) return 'from 1.1.77'; if (!canPlug()) return 'Android has no such command before 12';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); await act('pointer');
    const seen = {}, said = what => `${what}; Android gave out: ${given()}`, CUTOUT = 'com.android.internal.display.cutout.emulation.tall';
    // (Android 12's own SystemUI does not live with it on this emulator: ScreenDecorations ends it over and over, 98 times in run 52875485044.)
    if (Number(device.api) < 33) seen.noCutout = 'not on Android 12';
    else try { sh('cmd', 'overlay', 'enable', '--user', '0', CUTOUT); await sleep(3000); } catch (error) { seen.noCutout = String(error.message ?? error).slice(0, 200); }
    seen.cutout = sh('dumpsys', 'display').match(/DisplayCutout\{insets=(Rect\([^)]*\))/)?.[1] ?? 'none';
    const density = Number(sh('wm', 'density').match(/(\d+)\s*$/)[1]) / 160;
    // The arrow is black with a white edge: over the picture (four colours and a white square) black tells it, beside it (black) white does.
    const arrow = p => { const s = pixels(), found = []; const reach = Math.round(30 * density), [px, py] = p.at;
      for (let y = Math.max(0, py - reach); y < Math.min(s.h, py + reach); y++) for (let x = Math.max(0, px - reach); x < Math.min(s.w, px + reach); x++) {
        const over = x > p.x + 6 && x < p.x + p.width - 6 && y > p.y + 6 && y < p.y + p.height - 6, beside = x < p.x - 6 || x > p.x + p.width + 6 || y < p.y - 6 || y > p.y + p.height + 6, c = s.at(x, y);
        if (over && c.every(v => v < 24) || beside && c.every(v => v > 225)) found.push([x, y]);
      } return found; };
    // Android's own word on its bars: the windows that are on the screen now.
    const bars = () => sh('dumpsys', 'window', 'windows').split(/\n(?=  Window #\d+ )/).filter(w => /^  Window #\d+ Window\{\S+ \S+ (StatusBar|NavigationBar\d*|Taskbar)\}/.test(w) && /isOnScreen=true/.test(w) && /isVisible=true/.test(w)).map(w => w.match(/\{\S+ \S+ (\w+)\}/)[1]);
    const inSession = async what => { const all = []; for (const end = Date.now() + 2500; Date.now() < end;) { for (const b of bars()) if (!all.includes(b)) all.push(b); await sleep(200); } if (!all.length) return true; const came = `${what}: ${all.join(' and ')} came out`; if (since('1.1.77')) throw Error(said(came)); (seen.cameOut ??= []).push(came); };
    let mouse = null, pad = null;
    try {
      start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect(); await sleep(1500);
      const p = picture(); if (!p) throw Error('no picture'); seen.before = bars(); if (seen.before.length) throw Error('the bars are on the screen without a mouse: ' + seen.before);
      const move = (dx, dy, n) => Array.from({ length: n }, () => [2, 0, dx, 2, 1, dy]);
      mouse = await plug('Multitap mouse', [272, 273, 274], { rel: [0, 1, 6, 8] });
      await hears('move', 1, () => mouse.send(...move(0, 4, 20), 600));
      // Every edge, pushed on against it and left there.
      const [w, h] = p.screen, far = Math.ceil(Math.max(w, h) / 40) + 20, last = async () => (await state()).taps.filter(t => t.event === 'move').at(-1);
      seen.screen = p.screen; seen.picture = [p.x, p.y, p.width, p.height]; seen.ends = {}; seen.arrows = {};
      for (const [edge, dx, dy] of [['top', 0, -40], ['bottom', 0, 40], ['left', -40, 0], ['right', 40, 0]]) {
        await mouse.send(...move(dx, dy, far), 100); if (await inSession('the mouse at the ' + edge)) (seen.quiet ??= []).push(edge);
        const { x, y } = await last(), end = { top: y, bottom: 1 - y, left: x, right: 1 - x }[edge]; seen.ends[edge] = +(dx ? x : y).toFixed(5);
        writeFileSync(join(out, `edges-${edge}.png`), adb('exec-out', 'screencap', '-p'));
        // Where an arrow would stand: at the picture's side, and at the screen's.
        const over = [Math.round(p.x + x * p.width), Math.round(p.y + y * p.height)], beside = { top: [over[0], 0], bottom: [over[0], h - 1], left: [0, over[1]], right: [w - 1, over[1]] }[edge];
        seen.arrows[edge] = arrow({ ...p, at: over }).length + arrow({ ...p, at: beside }).length;
        if (since('1.1.77') && (end > 0.0005 || seen.arrows[edge])) throw Error(said(`the mouse at the ${edge}: the desktop's cursor is at ${x}, ${y}, and ${seen.arrows[edge]} points of an arrow show: ${JSON.stringify(seen)}`));
        await mouse.send(...move(-dx / 2, -dy / 2, 20), 200);
      }
      // How far it goes: from the upper left corner of the screen, slowly, at a hand's pace and fast; in parts of the picture.
      // What Android's own pointer did for the same counts is measured with an app before 1.1.77 and compared by hand.
      seen.travel = {};
      for (const [pace, counts, n] of [['slow', 2, 60], ['hand', 12, 25], ['fast', 40, 8]]) {
        await mouse.send(...move(-40, -40, far), 700);
        // Into the picture first, wherever its letterbox ends.
        await mouse.send(...move(2, 0, 20), 60, ...move(0, 2, 20), 700); const place = async () => (await state()).taps.filter(t => t.event === 'move').at(-1);
        await mouse.send(...Array(Math.ceil(p.y / 4)).fill([2, 1, 2]), 700); const from = await place(); await mouse.send(...move(counts, 0, n), 700); const to = await place();
        seen.travel[pace] = { counts: counts * n, pixels: Math.round((to.x - from.x) * p.width), from: +from.x.toFixed(3), to: +to.x.toFixed(3) };
      }
      writeFileSync(join(out, 'edges-pointer.png'), adb('exec-out', 'screencap', '-p'));
      // (An older app's bars lie over the picture now and take the click: what it was asked for is known here.)
      if (seen.cameOut) throw Error(JSON.stringify(seen));
      // A click and a wheel notch on the picture, where the pointer is.
      seen.click = await click('left', () => mouse.send([1, 272, 1], 80, [1, 272, 0], 300)); seen.rightClick = await click('right', () => mouse.send([1, 273, 1], 80, [1, 273, 0], 300));
      const wheel = (await state()).wheel.y; await mouse.send([2, 8, -1], 800); seen.notch = ((await state()).wheel.y - wheel) / 120; if (seen.notch !== -1) throw Error(said('one notch towards the person came as ' + seen.notch));
      // A finger that touches the picture while a button is held changes nothing: one press, one release, and the mouse goes on.
      await mouse.send(...move(20, 20, 12), 500);
      seen.withAFinger = await buttons(async () => { await mouse.send([1, 272, 1], 100, ...move(4, 0, 10), 100); tap(Math.round(p.x + p.width * 3 / 4), Math.round(p.y + p.height / 4)); await sleep(500); await mouse.send(...move(4, 0, 10), 100, [1, 272, 0], 300); });
      if (since('1.1.77') && seen.withAFinger !== 'left down, left up') throw Error(said('the left button held while a finger touched the picture came as: ' + seen.withAFinger));
      seen.clickAfter = await click('left', () => mouse.send(...move(2, 0, 10), 200, [1, 272, 1], 80, [1, 272, 0], 300));
      seen.fingerAfter = await buttons(async () => tap(Math.round(p.x + p.width * 3 / 4), Math.round(p.y + p.height / 4)));
      if (seen.fingerAfter !== 'left down, left up') throw Error(said('a tap after it came as: ' + seen.fingerAfter));
      // A finger that moves on the screen does not make the mouse's buttons dead: the press ends what the finger does.
      const thumb = spawn('adb', ['shell', 'input', 'swipe', ...[p.x + p.width / 4, p.y + p.height / 4, p.x + p.width * 3 / 4, p.y + p.height / 4, 4000].map(v => String(Math.round(v)))], { stdio: 'ignore' }), lifted = new Promise(done => thumb.on('exit', done));
      await sleep(1500); seen.withAThumb = await buttons(async () => { await mouse.send([1, 272, 1], 100, ...move(4, 0, 10), 100, [1, 272, 0], 200); await lifted; });
      if (since('1.1.77') && seen.withAThumb !== 'left down, left up') throw Error(said('a click while a finger moved on the picture came as: ' + seen.withAThumb));
      // A finger from the edge: the bars come, as before, and go by themselves.
      sh('input', 'swipe', w >> 1, '2', w >> 1, Math.round(h * 0.35), '200'); seen.byFinger = (await until('the bars after a swipe with a finger', 5000, () => { const b = bars(); return b.length ? b : null; })).value;
      writeFileSync(join(out, 'edges-finger.png'), adb('exec-out', 'screencap', '-p')); await until('the bars gone again', 15_000, () => !bars().length);
      // The question before leaving, answered with the same mouse: the arrow is on the screen, and the stream goes on.
      const { starts, stops } = await state(); sh('input', 'keyevent', '4'); const { value: no } = await until('the Cancel button in the question', 10_000, () => nodes().filter(n => n.enabled && /^Cancel$/.test(n.label)).at(-1));
      await mouse.send(...move(-40, -40, far), 700); await mouse.send(...move(1, 1, 5), 300);
      writeFileSync(join(out, 'edges-question.png'), adb('exec-out', 'screencap', '-p')); await inSession('the mouse in the corner over a question'); seen.cancel = [no.x, no.y];
      // The mouse goes on once the question is off the screen: on a slow machine it was still there 0.8 s after Back, and took the moves (run 53067414060).
      const back = Date.now(); sh('input', 'keyevent', '4'); await until('the question gone after Back', 10_000, () => !nodes().some(n => n.enabled && /^Cancel$/.test(n.label))); seen.questionGoneMs = Date.now() - back;
      const after = await state(); if (after.stops !== stops || after.starts !== starts) throw Error('the stream ended');
      try { await hears('move', 1, () => mouse.send(...move(4, 4, 30), 300)); } catch (error) { writeFileSync(join(out, 'edges-after-question.png'), adb('exec-out', 'screencap', '-p')); throw error; } seen.taken = sh('dumpsys', 'input').match(/Pointer ?Capture[^\n]*/i)?.[0]?.trim();
      if (Number(device.api) < 37) seen.pad = "before Android 17 a touchpad's pointer is Android's"; else if (since('1.1.87') || only) {
        await mouse.unplug(); mouse = null; if (Number(device.api) >= 34) sh('settings', 'put', 'system', 'touchpad_tap_to_click', '1');
        pad = await plug('Multitap touchpad', ...PAD); const of = seen.pad = { ends: {}, arrows: {}, cameOut: [] }, stroke = (from, to, ms) => [down(1, from), 30, ...slide(1, from, to, ms), 100, up(1), 200];
        await hears('move', 1, () => pad.send(...stroke([0, -4], [0, 4], 200), ...stroke([0, 4], [0, -4], 200), ...stroke([0, -4], [0, 4], 200), 600));
        for (const [edge, from, to] of [['top', [0, 20], [0, -20]], ['bottom', [0, -20], [0, 20]], ['left', [30, 0], [-30, 0]], ['right', [-30, 0], [30, 0]]]) {
          for (let i = 0; i < 4; i++) await pad.send(...stroke(from, to, 150)); const came = []; for (const end = Date.now() + 2500; Date.now() < end;) { for (const b of bars()) if (!came.includes(b)) came.push(b); await sleep(200); }
          if (came.length) of.cameOut.push(`${edge}: ${came.join(' and ')}`); const { x, y } = await last(), side = edge === 'left' || edge === 'right', end = { top: y, bottom: 1 - y, left: x, right: 1 - x }[edge]; of.ends[edge] = +(side ? x : y).toFixed(5);
          writeFileSync(join(out, `edges-pad-${edge}.png`), adb('exec-out', 'screencap', '-p'));
          const over = [Math.round(p.x + x * p.width), Math.round(p.y + y * p.height)], beside = { top: [over[0], 0], bottom: [over[0], h - 1], left: [0, over[1]], right: [w - 1, over[1]] }[edge]; of.arrows[edge] = arrow({ ...p, at: over }).length + arrow({ ...p, at: beside }).length;
          if (!came.length && (end > 0.0005 || of.arrows[edge])) throw Error(said(`the touchpad at the ${edge}: the desktop's cursor is at ${x}, ${y}, and ${of.arrows[edge]} points of an arrow show: ${JSON.stringify(seen)}`));
          await pad.send(...stroke(to, from, 400), 200);
        }
        // How far a millimetre of the pad goes, at a hand's pace and slowly, in pixels; Android's own pointer is measured by an app that leaves it alone.
        for (const [pace, mm, ms] of [['slow', 10, 500], ['hand', 20, 200]]) { for (let i = 0; i < 3; i++) await pad.send(...stroke([30, 0], [-30, 0], 150)); await pad.send(...stroke([0, 0], [10, 0], 200)); const a = await last(); await pad.send(...stroke([0, 0], [mm, 0], ms)); const b = await last(); (of.travel ??= {})[pace] = { mm, pixels: Math.round((b.x - a.x) * p.width) }; }
        // The same way five times, there and back: a machine that stands still for a moment makes one of them another hand's pace.
        of.hands = []; for (let i = 0; i < 5; i++) { await pad.send(...stroke([10, 0], [-10, 0], 200)); const a = await last(); await pad.send(...stroke([-10, 0], [10, 0], 200)); of.hands.push(Math.round(((await last()).x - a.x) * p.width)); }
        if (of.cameOut.length) throw Error(said('with a touchpad came out: ' + JSON.stringify(of)));
        of.tap = await click('left', () => pad.send(down(1), 60, up(1), 500)); of.twoFingerTap = await click('right', () => pad.send(down(2), 60, up(2), 500));
        for (const [way, y] of [['up', -9], ['down', 9]]) { const from = (await state()).wheel.y; await pad.send(down(2, [0, -y]), 120, ...slide(2, [0, -y], [0, y], 300), 150, up(2), 600); of[way] = +(((await state()).wheel.y - from) / 120).toFixed(2); if (Math.sign(of[way]) !== Math.sign(y)) throw Error(said(`two fingers ${way} came as ${of[way]}`)); }
        of.drag = await buttons(() => pad.send(down(1, [0, 5]), 150, [1, 272, 1], ...tremble(1, [0, 5], 200), ...slide(1, [0, 5], [0, -5], 300), 100, [1, 272, 0], 200, up(1), 300)); if (of.drag !== 'left down, left up') throw Error(said('the pressed pad that moves came as: ' + of.drag));
      }
    } finally { await mouse?.unplug(); await pad?.unplug(); await act('nopointer'); if (!seen.noCutout) sh('cmd', 'overlay', 'disable', '--user', '0', CUTOUT); }
    return seen;
  },
  // pad-frame-v1: which way a held touchpad goes. Android's own kind, upright and with the device on its side; and one that has the name of the
  // trackpad in Samsung's keyboard covers and says every way as the tablet's panel lies, as that one does (on the owner's Galaxy Tab left and
  // right were up and down with app 1.1.87). One finger moves the cursor, two turn the page: both go the same way with either pad, however
  // the screen stands.
  async padFrame() {
    if (!since('1.1.88') && !only) return 'from 1.1.88'; if (Number(device.api) < 37) return "before Android 17 a touchpad's pointer is Android's";
    const WAYS = { right: [1, 0], down: [0, 1], left: [-1, 0], up: [0, -1] }, seen = {}, last = async () => (await state()).taps.filter(t => t.event === 'move').at(-1);
    const fail = (what, more) => Error(`${what}: ${JSON.stringify({ ...seen, ...more, given: given() })}`);
    const taken = async what => { const modes = [...sh('dumpsys', 'input').matchAll(/Pointer capture mode: (\w+)/g)].map(m => m[1]); if (!modes.includes('RELATIVE')) throw fail(`${what}: the app does not have the pointer (${modes})`); };
    const stroke = (from, to, ms) => [down(1, from), 30, ...slide(1, from, to, ms), 100, up(1), 400], flip = v => v.map(n => -n);
    // How far the desktop's cursor goes for a finger's 16 mm, in points of the screen: the other way first, so that there is room. raw: what the pad says for a way.
    const goes = async (pad, raw) => { const p = picture(), found = {}; if (!p) throw Error('no picture'); const gone = (a, b) => [Math.round((b.x - a.x) * p.width), Math.round((b.y - a.y) * p.height)];
      // Where the cursor stands after a stroke: away from where it was, and still. seen.lateMs: how long after a stroke's last movement the last of it came.
      const after = async (from, to) => { const was = await last(); await pad.send(...stroke(from, to, 400)); const sent = Date.now(); let now = await last(), moved = null;
        while (Date.now() < sent + 3000) { moved = now; await sleep(300); now = await last(); if (now.at === moved.at && Math.hypot(...gone(was, now)) > 60) break; }
        if (now.at !== was.at) seen.lateMs = Math.max(seen.lateMs ?? 0, now.at - sent + 500); return now; };
      for (const [way, v] of Object.entries(WAYS)) for (let again = 0; ; again++) {
        const at = raw(v).map(n => n * 8), a = await after(at, flip(at)), b = await after(flip(at), at), [dx, dy] = gone(a, b), along = dx * v[0] + dy * v[1], beside = Math.abs(dx * v[1] + dy * v[0]); found[way] = [dx, dy];
        if (along > 60 && beside <= along / 3) break;
        // A stroke can come short, or not at all: Android's own touchpad code leaves out a part of a quick one on this machine, with its own pointer just as well (app 1.1.86: 6 of 18, 53275551272). What came of it went the right way, so it is made again, and counted.
        if (again < 2 && along >= 0 && beside <= Math.max(along / 3, 3)) { seen.short = (seen.short ?? 0) + 1; continue; }
        throw fail(`a finger that goes ${way} took the desktop's cursor ${dx}, ${dy}`, { found });
      }
      return found; };
    // Two fingers, 18 mm up and 18 mm to the right: what the desktop's wheel turned, in notches.
    const turns = async (pad, raw) => { const found = {}; for (const [way, v, axis, other] of [['up', WAYS.up, 'y', 'x'], ['right', WAYS.right, 'x', 'y']]) for (let again = 0; ; again++) {
      const at = raw(v).map(n => n * 9), was = (await state()).wheel; await pad.send(down(2, flip(at)), 120, ...slide(2, flip(at), at, 400), 150, up(2), 600); await until('the wheel', 3000, async () => (await state()).wheel[axis] !== was[axis]).catch(() => null);
      const now = (await state()).wheel, by = +((now[axis] - was[axis]) / 120).toFixed(2), beside = Math.abs(now[other] - was[other]) / 120; found[way] = by;
      // The page goes with the fingers: both ways are a wheel that is turned to less.
      if (by <= -0.3 && beside <= -by / 3) break; if (again < 2 && by <= 0 && beside <= Math.max(-by / 3, 0.1)) { seen.short = (seen.short ?? 0) + 1; continue; }
      throw fail(`two fingers that go ${way} turned the wheel by ${by}, and the other way by ${beside.toFixed(2)}`, { found });
    } return found; };
    const stands = async turn => { sh('settings', 'put', 'system', 'user_rotation', String(turn)); await until('the picture the other way', 15_000, () => { const p = picture(); return p && (p.screen[0] > p.screen[1]) === (turn % 2 === 1) ? p : null; }); await sleep(1500); };
    const warm = pad => hears('move', 1, () => pad.send(...stroke([-9, 0], [9, 0], 180), ...stroke([0, -9], [0, 9], 180), ...stroke([9, 0], [-9, 0], 180), 300));
    // What a pad that lies as the panel does says for a way of the person's, with the screen turned by so many quarters.
    const LIES = [v => v, ([x, y]) => [-y, x], null, ([x, y]) => [y, -x]];
    let pad = null;
    try {
      await act('pointer'); sh('settings', 'put', 'system', 'touchpad_tap_to_click', '1'); sh('settings', 'put', 'system', 'accelerometer_rotation', '0');
      sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); await connect(); await sleep(1500);
      for (const [who, name, turnsOf] of [['own', 'Multitap touchpad', [0, 1]], ['samsung', 'sec_touchpad_pogo', [1, 3, 0]]]) {
        pad = await plug(name, ...PAD); const of = seen[who] = {};
        for (const turn of turnsOf) { await stands(turn); await warm(pad); const raw = who === 'own' ? v => v : LIES[turn]; of[turn * 90] = { goes: await goes(pad, raw), turns: await turns(pad, raw) }; await taken(`${name}, turned by ${turn * 90}`); }
        writeFileSync(join(out, `pad-${who}.png`), adb('exec-out', 'screencap', '-p')); await pad.unplug(); pad = null; await sleep(1000);
      }
    } finally { await pad?.unplug(); sh('settings', 'put', 'system', 'user_rotation', '0'); await act('nopointer'); }
    return seen;
  },
  // The same beginning, and a little later UDP goes through on the same network: the server's next grant, 30 s after the first, finds it.
  async udpAgain() {
    if (!since('1.1.68')) return 'from 1.1.68';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running()); start(); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000);
    path('loss', '100%'); try { await connect(); await sleep(6000); if ((await state()).path === 'udp') throw Error('UDP went through'); } finally { path('delay', '0ms'); }
    const { starts } = await state(), { ms } = await until('video on UDP after the next grant', 45_000, async () => { const s = await state(); return s.path === 'udp' && s.udp.feedbacks > 5; });
    const p = await moving('on UDP', 8000); if ((await state()).starts !== starts) throw Error('a new session instead of the same one'); return { ms, ...p };
  },
  // The icon on the home screen starts the app: the question comes once somebody has signed in.
  async shortcutCold() {
    if (!since('1.1.68')) return 'from 1.1.68';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running());
    const icon = await homeIcon('Probe desktop'); tap(icon.x, icon.y); await see(/^Sign in$/, 40_000); await signIn(); return { askedMs: await asked() };
  },
  // A text shared while the app is not running: it is in the phone's clipboard, and the app that opens says so.
  async shareText() {
    if (!since('1.1.63')) return 'from 1.1.63';
    sh('am', 'force-stop', app); await until('the app to end', 10_000, () => !running());
    sh('am', 'start', '-n', app + '/.ShareActivity', '-a', 'android.intent.action.SEND', '-t', 'text/plain', '--es', 'android.intent.extra.TEXT', 'hello-from-the-phone');
    const { value, ms } = await see(/^Copied\. Paste it/, 40_000); await see(/^Sign in$/, 40_000); await signIn(); await see(/Probe desktop/, 30_000); return { said: value.label, ms };
  },
  // Shared before any desktop is open: the list says so, and the files wait until one is.
  async shareFirst() {
    if (!since('1.1.63')) return 'from 1.1.63';
    const listMs = await share('probe-1.png', 'probe-2.mp4'); const { value } = await see(/^Open the desktop/); const p = await connect(); await act('hold');
    try { return { listMs, line: value.label, connectMs: p.ms, ...await drop(0.75, 0.25, 'probe-1.png', 'probe-2.mp4') }; } finally { await act('move'); }
  },
  // The app's icon after a share began it: the same window, with the desktop still open.
  async again() {
    if (!since('1.1.63')) return connect();
    sh('input', 'keyevent', '3'); await sleep(1500); sh('am', 'start', '-W', '-a', 'android.intent.action.MAIN', '-c', 'android.intent.category.LAUNCHER', '-n', app + '/.MainActivity');
    // (The files may have failed with the desktop open all the same: the picture says it.)
    const seen = await until('the desktop', 5000, picture).catch(() => null); return seen ? moving('still open', 15_000) : connect();
  },
  // The desktop that is open, chosen on the home screen: it is simply in front again.
  async shortcutOpen() {
    if (!since('1.1.68')) return 'from 1.1.68';
    const { starts } = await state(), icon = await homeIcon('Probe desktop'); tap(icon.x, icon.y);
    const p = await moving('still open', 15_000); if ((await state()).starts !== starts) throw Error('a new session instead of the same one'); return p;
  },
  // both-devices-v1: the PC signs in while a desktop is open here, which goes on; then it signs this phone out. The picture goes, the app says why
  // and asks for the sign-in, and the PC stays signed in after it. An app before 1.1.72 cannot sign the PC out: its sign-in takes its place.
  async signedOutByPc() {
    const before = await state(), seen = {}; await act('pcin'); let { other } = await state(); if (other.answer !== 'signed in') throw Error('the PC was not signed in: ' + other.answer);
    seen.beside = await moving('the desktop here', 15_000); if ((await state()).starts !== before.starts) throw Error('a new session instead of the same one');
    await act('otherout'); ({ other } = await state()); if (other.signedOut !== 1) throw Error('the PC signed out ' + other.signedOut);
    seen.saidMs = (await see(/^You were signed out from another device|^You signed in somewhere else/, 20_000)).ms; writeFileSync(join(out, 'signed-out-by-pc.png'), adb('exec-out', 'screencap', '-p'));
    await until('session.stop at the Host', 10_000, async () => (await state()).stops > before.stops); await press(/^OK$/); await see(/^Sign in$/, 20_000); await signIn();
    const { value: next } = await see(/^Stream$|^Sign out and sign in$/, 30_000); seen.asked = /^Sign out/.test(next.label); if (seen.asked === since('1.1.72')) throw Error(seen.asked ? 'asked about the PC, which stays signed in' : 'an app before 1.1.72 came in beside the PC');
    if (seen.asked) { await press(/^Sign out and sign in$/); await see(/^Stream$/, 30_000); if ((await state()).other.ended !== 'pc_login_replaced') throw Error('the PC is still signed in'); return seen; }
    await see(/^Also signed in on a PC/, 15_000); if ((await state()).other.ended) throw Error('the PC is signed out'); await act('otheraway'); await until('the line goes', 10_000, () => { const all = nodes(); return all.length > 3 && !all.some(n => /^Also signed in on/.test(n.label)); }); return seen;
  },
  // app-monitoring-v1: the list of a person has no Monitoring (the buttons at the top are named by tooltips, which the dump does not have:
  // they are counted, and Monitoring is the first of them). An administrator makes the account an administrator (its sign-ins end with
  // that, as with every change of what an account is), and the list of the next sign-in has it: who is signed in now, the day's history and
  // the statistics, as the real server tells them. Made a person again, the sign-in ends and the window goes with it.
  async monitoring() {
    if (!since('1.1.73')) return 'from 1.1.73';
    const shot = name => writeFileSync(join(out, name + '.png'), adb('exec-out', 'screencap', '-p')), has = pattern => nodes().some(n => pattern.test(n.label));
    // The buttons without a name in the row of the account menu, from the left.
    const buttons = async () => (await until('the buttons beside the account menu', 15_000, () => {
      const all = nodes(), menu = all.find(n => /^Account menu/.test(n.label)); if (!menu) return null;
      const row = all.filter(n => !n.label && n.enabled && /Button/.test(n.kind ?? '') && Math.abs(n.y - menu.y) < menu.h / 2 && n.x < menu.x && n.w < menu.w * 2).sort((a, b) => a.x - b.x); return row.length ? row : null;
    })).value;
    const again = async () => { const { value: first } = await see(/^OK$|^Sign in$/, 30_000); if (/^OK$/.test(first.label)) { tap(first.x, first.y); await see(/^Sign in$/, 20_000); } };
    // (With only the first steps asked for, a desktop is open here: it ends with the sign-in, and the list is looked at once the account is a person again.)
    const seen = {}; if (!picture()) { await see(/^Stream$/, 30_000); await sleep(1500); seen.personButtons = (await buttons()).length; }
    await act('admin'); await again(); seen.asAdministrator = nodes().map(n => n.label).filter(Boolean).slice(0, 12);
    await signIn(); await see(/^Stream$/, 30_000); await sleep(1500);
    const mine = await buttons(); seen.administratorButtons = mine.length; shot('monitoring-list');
    if (seen.personButtons !== undefined && mine.length !== seen.personButtons + 1) throw Error(`an administrator has ${mine.length} buttons at the top, a person had ${seen.personButtons}`);
    tap(mine[0].x, mine[0].y);
    // A card or a row of the window is one name to a screen reader, its texts after each other, and so are the texts above the tabs:
    // the name that holds every part.
    const within = async (ms, ...parts) => { const found = await see(new RegExp('^' + parts.map(p => `(?=.*${p})`).join('')), ms); return { ms: found.ms, label: found.value.label }; };
    const shown = (...parts) => within(15_000, ...parts);
    // What stands further down a page than the screen is high is no name yet: the page is moved up, a part of the screen at a
    // time, until it is one.
    const [wide, high] = sh('wm', 'size').match(/(\d+)x(\d+)\s*$/).slice(1).map(Number);
    const reach = async (...parts) => { for (let moves = 0; ; moves++) { try { return { ...await within(moves ? 4000 : 6000, ...parts), moves }; } catch (e) { if (moves >= 8) throw e; sh('input', 'swipe', ...[wide >> 1, Math.round(high * 0.7), wide >> 1, Math.round(high * 0.35), 500].map(String)); await sleep(900); } } };
    const top = await shown('Signed in now [1-9]', 'Connected now \\d', 'Sign-ins today ([2-9]|[1-9]\\d)', 'Connections today \\d', 'As of \\d\\d:\\d\\d:\\d\\d'); seen.openMs = top.ms; seen.top = top.label;
    // The account itself, marked as the one who looks, signed in from this Android app since a time.
    seen.person = (await shown('(^| )probe You Signed in(?! now)', 'Sign-in Since \\d\\d:\\d\\d', 'Android( \\d+\\.\\d+\\.\\d+)? · ')).label;
    if (has(/^Stream$/)) throw Error('the list behind the window is read along with it');
    // From 1.1.74 (a server from 1.2.124): how many were connected at once today (nobody is while the phone looks: the most of today
    // with its time, or that there was none), the day as a line per person, and the period in four numbers.
    const more = since('1.1.74');
    if (more) seen.atOnce = (await shown('At once today', '(None yet|Peak [1-9]\\d* · \\d\\d:\\d\\d)')).label;
    // From 1.1.75: nobody is connected while the phone looks, and the place of the desktops' cards says so.
    if (since('1.1.75')) seen.nobody = (await shown('^No desktop is in use right now\\.$')).label;
    shot('monitoring-now');
    await press(/^History$/); seen.history = (await shown('(^| )probe ', 'Sign-in · Android', '\\d\\d:\\d\\d ~ Now', 'Ongoing')).label; shot('monitoring-history');
    if (more) {
      await press(/^Timeline$/); seen.day = (await shown('^1 person · .+ in total$')).label;
      seen.line = (await shown('^probe · Sign-in · \\d\\d:\\d\\d ~ Now · .+ · Ongoing')).label; shot('monitoring-timeline');
      await press(/^List$/); await shown('(^| )probe ', 'Sign-in · Android', '\\d\\d:\\d\\d ~ Now', 'Ongoing');
    }
    await press(/^Statistics$/);
    if (more) { seen.tiles = (await shown('Time connected', 'Connections \\d', 'People \\d', 'Peak at once \\d')).label; shot('monitoring-tiles'); }
    // The people and their total: under the pictures of the period from 1.1.74, at the top before.
    const total = await reach('Total .+ · Connections \\d+ · Sign-ins [1-9]'); seen.total = total.label;
    const person = await reach('(^| )probe ', 'Connections \\d+ · Sign-ins [1-9]'); seen.statistics = person.label; seen.moves = total.moves + person.moves;
    shot('monitoring-statistics');
    const at = Date.now(), ofTheWindow = /Signed in now|Sign-ins today|Connections today|Total .+ · Connections \d/; await act('person');
    // The app says that the sign-in ended, or is at its sign-in already: nothing of the window is on the screen then.
    await again(); seen.goneMs = Date.now() - at; const left = nodes().map(n => n.label).filter(l => ofTheWindow.test(l)); if (left.length) throw Error('still on the screen: ' + left.join(' | '));
    shot('monitoring-left'); await signIn(); await see(/^Stream$/, 30_000); await sleep(1500);
    seen.personAgainButtons = (await buttons()).length; if (seen.personAgainButtons !== mine.length - 1) throw Error(`a person again has ${seen.personAgainButtons} buttons at the top, the administrator had ${mine.length}`);
    return seen;
  },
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
  if (!row.ok && !stopped && row.running && !front()) { sh('cmd', 'statusbar', 'collapse'); await sleep(1000); start(); } // what this step left in front is not the next one's failure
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
