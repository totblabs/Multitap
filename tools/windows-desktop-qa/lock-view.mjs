// What the tests of the lock screen in the stream (lock-stream-v1) share: lock-screen.mjs beside this file (GitHub's own Windows Server) and
// ../win11-qa/lock-stream.mjs (a real Windows 11). This machine is an approved local PC of the real server (server.mjs, PROBE_PC) or a VM of it,
// viewer.mjs is the app. Windows is locked with its own LockWorkStation and opened only with what goes through the stream.
// The pictures are kept as <what>-<width>x<height>.h264 and looked at here with ffmpeg (FFMPEG): while Windows is locked not one of them may show
// the desktop (the four colours of screen.ps1), and from "ready" on they must.
import { execFile } from 'node:child_process';
import { copyFileSync, existsSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { now, out, sleep, state, until } from './viewer.mjs';

// The stream that is used now.
export const seat = { stream: null };
export const report = async () => (await state()).host?.capabilities ?? {};
// The Host's own word for it, which reads the same with every server.
export const isLocked = async () => (await report()).consoleRecoveryReason === 'windows_session_locked';
export const lockWindows = () => new Promise((done, fail) => execFile('rundll32.exe', ['user32.dll,LockWorkStation'], error => error ? fail(error) : done()));
export async function lock() { await lockWindows(); return (await until('the Host to say that Windows is locked', 20_000, isLocked, 50)).ms; }
export const powershell = (command, ms = 120_000) => new Promise((done, fail) => execFile('powershell.exe', ['-NoProfile', '-Command', command], { timeout: ms, windowsHide: true }, (error, text) => error ? fail(error) : done(String(text).trim())));

// What the Host said in this stream of the lock, from a place on.
export const words = (from = 0) => (seat.stream.locks ?? []).slice(from), count = () => (seat.stream?.locks ?? []).length;
const has = (from, what) => words(from).some(v => v.state === what);
export const said = (from, what, ms) => until(`"${what}"`, ms, () => seat.stream.live() && words(from).find(v => v.state === what));

const press = (vk, scan, down) => seat.stream.send({ type: 'input', event: 'key', vk, scan, down, extended: false, ...seat.stream.at() });
export const key = async (vk, scan) => { for (const down of [true, false]) { press(vk, scan, down); await sleep(60); } };
export const space = () => key(32, 57), enter = () => key(13, 28);
export const move = (x, y) => seat.stream.send({ type: 'input', event: 'move', ...seat.stream.at(x, y) });
export const click = async (x, y) => { move(x, y); await sleep(60); for (const down of [true, false]) { seat.stream.send({ type: 'input', event: 'button', button: 'left', down, ...seat.stream.at(x, y) }); await sleep(60); } };
export const tap = async (x, y) => { for (const phase of ['down', 'up']) { seat.stream.send({ type: 'input', event: 'touch', contacts: [{ id: 1, phase, x, y }] }); await sleep(80); } };
// By the places of the keys, as a keyboard sends it, or by its characters, as the phone's keyboard does (a stream with { text: true }).
const scans = Object.fromEntries([['1234567890-', 2], ['qwertyuiop', 16], ['asdfghjkl', 30], ['zxcvbnm', 44]].flatMap(([row, from]) => [...row].map((c, n) => [c, from + n])));
export async function type(text, byPlace = true) {
  if (!byPlace) { for (const c of text) { seat.stream.send({ type: 'input', event: 'text', text: c }); await sleep(40); } return; }
  for (const c of text) {
    const scan = scans[c.toLowerCase()], vk = c === '-' ? 0xbd : c.toUpperCase().charCodeAt(0), upper = /[A-Z]/.test(c); if (!scan) throw Error('no place for ' + c);
    if (upper) { press(0xa0, 42, true); await sleep(40); } await key(vk, scan); if (upper) { press(0xa0, 42, false); await sleep(40); }
  }
}
// As a person opens it: something to see where to sign in, then Enter, as often as it takes; with a password that first. `first`: what takes the
// clock away. Then the desktop: "ready" and how long that took.
export async function open(from, first, password = null, byPlace = true) {
  const began = now(), pressed = []; await sleep(1200);
  for (let n = 0; n < (password === null ? 6 : 3) && !has(from, 'unlocked'); n++) {
    await first(); pressed.push(Math.round(now() - began));
    if (password === null) await until('the unlock', 3500, () => has(from, 'unlocked')).catch(() => 0); else { await sleep(2500); await type(password, byPlace); await sleep(300); }
    if (!has(from, 'unlocked')) { await enter(); await until('the unlock', password === null ? 5000 : 9000, () => has(from, 'unlocked')).catch(() => 0); }
  }
  seat.stream.live(); const at = words(from).find(v => v.state === 'unlocked'); if (!at) throw Error(`nothing in the stream opened it: ${JSON.stringify(words(from))}`);
  const end = (await until('"ready"', 90_000, () => seat.stream.live() && words(from).find(v => v.state === 'ready' || v.state === 'display_failed'), 5)).value;
  if (end.state !== 'ready') throw Error('display_failed'); return { tries: pressed.length, unlockedAfterMs: Math.round(at.at - began), readyAfterMs: Math.round(end.at - at.at) };
}
// The clock is taken away and a wrong password given: nothing may open, and the stream goes on.
export async function wrong(from, first, text = 'nope-1') {
  await sleep(1200); await first(); await sleep(2500); await type(text); await sleep(300); await enter(); await sleep(6000); seat.stream.live();
  if (words(from).some(v => v.state !== 'locked') || !await isLocked()) throw Error('a wrong password: ' + JSON.stringify({ words: words(from), locked: await isLocked() }));
  await enter(); await sleep(1500); // Windows says that it was wrong, and waits for this.
}

// A sound plays at the desktop: the pieces of it that came. Where this machine has no sound device there is nothing to hear: null.
export async function hear(file = 'C:\\Windows\\Media\\Alarm01.wav') {
  if (!Number(await powershell('@(Get-PnpDevice -Class AudioEndpoint -PresentOnly -ErrorAction SilentlyContinue | Where-Object Status -eq OK).Count'))) return null;
  const before = seat.stream.sound; await powershell(`(New-Object Media.SoundPlayer '${file}').PlaySync()`); return seat.stream.sound - before;
}

// Every picture of a file, made small: how much of it is the desktop's test picture, and of the last one how much there is to see at all. It is
// a copy of the file as it is now, and this program goes on meanwhile: a server ends a stream that answers nothing for some seconds (run 53083240563).
const ffmpeg = process.env.FFMPEG || 'ffmpeg', want = [[255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 0]], W = 160, H = 90;
export async function look(what, width, height, shows) {
  const file = join(out, `${what}-${width}x${height}.h264`); if (!existsSync(file) || !readFileSync(file).length) throw Error(`no pictures of "${what}"`);
  const now = file + '.now'; copyFileSync(file, now); const at = readFileSync(file + '.at', 'utf8').trim().split('\n').map(Number);
  const run = args => new Promise((done, fail) => execFile(ffmpeg, ['-v', 'error', ...args], { encoding: 'buffer', maxBuffer: 2 ** 31 - 1, windowsHide: true }, (error, text, said) => error ? fail(Error(`ffmpeg: ${error.code ?? error.signal} ${String(said).slice(-300)}`)) : done(text)));
  const raw = await run(['-i', now, '-vf', `scale=${W}:${H}:flags=area`, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']), one = W * H * 3, pictures = raw.length / one;
  // Three of the four colours in their quarters, each at most of its nine places: the desktop, also where something lies over a part of it.
  const quarters = n => want.filter((c, q) => { let right = 0; for (const a of [.1, .25, .4]) for (const b of [.05, .2, .38]) { const x = Math.floor(W * (q % 2 ? .5 + a : a)), y = Math.floor(H * (q > 1 ? 1 - b : b)), o = n * one + (y * W + x) * 3; if (c.every((v, i) => Math.abs(v - raw[o + i]) < 48)) right++; } return right >= 6; }).length;
  const desk = []; for (let n = 0; n < pictures; n++) desk.push(quarters(n));
  const colours = new Set(); let lit = 0; for (let o = (pictures - 1) * one; o < pictures * one; o += 3) { const v = raw[o] + raw[o + 1] + raw[o + 2]; if (v > 48) lit++; if (colours.size < 999) colours.add((raw[o] >> 3) << 10 | (raw[o + 1] >> 3) << 5 | raw[o + 2] >> 3); }
  // The last one in full size, for a person to look at.
  await run(['-y', '-sseof', '-3', '-i', now, '-update', '1', join(out, `${what}-last.png`)]); rmSync(now);
  const told = { pictures, ofTheDesktop: desk.filter(v => v >= 3).length, last: { lit: +(lit / (W * H)).toFixed(3), colours: colours.size, quarters: desk.at(-1) } };
  if (!shows) { const n = desk.findIndex(v => v >= 2); if (n >= 0) throw Error(`picture ${n} of ${pictures} shows the desktop of a locked Windows: ${JSON.stringify(told)}`); if (told.last.lit < 0.003 || told.last.colours < 6) throw Error(`there is nothing to see: ${JSON.stringify(told)}`); }
  else { const n = desk.findIndex(v => v === 4); told.firstRight = n; told.firstRightMs = n < 0 ? null : at[n] - at[0]; if (n < 0 || desk.at(-1) !== 4) throw Error(`the desktop does not come: ${JSON.stringify(told)}`); }
  return told;
}
// Has the PC its own displays again after a stream? `own`, `left`: the rows of layout.ps1 before and after it. Every display on an adapter that showed one
// before has to stand as it did: its size, its place, the first or not (Windows may number it anew). A display on an adapter that showed none before is told,
// not judged: the machine at GitHub that has no monitor of its own gets QEMU's back as soon as Windows lays the displays out anew. Only then may the Host's
// own monitor be off, which is on where there is no other, and where it was off before it has to be off.
const hosts = 'root\\sunshinevirtualdisplay', standing = row => row.displays.map((d, n) => ({ adapter: row.adapters[n].toLowerCase(), at: d.slice(d.indexOf(' ') + 1), display: d }));
export function ownAgain(own, left) {
  const was = standing(own), now = standing(left), others = now.filter(d => d.adapter !== hosts && !was.some(w => w.adapter === d.adapter)), same = (a, b) => a.adapter === b.adapter && a.at === b.at;
  if (now.some(d => !others.includes(d) && !was.some(w => same(w, d))) || was.some(w => !now.some(d => same(w, d)) && !(others.length && w.adapter === hosts)))
    throw Error(`the displays are ${JSON.stringify(left.displays)}, not ${JSON.stringify(own.displays)}`);
  return { left: left.displays, ...(others.length ? { others: others.map(d => `${d.display} on ${d.adapter}`) } : {}) };
}
// What the Host wrote down of it: hostAction 200 stage 266; 244 and 246, the prompts of Windows and a stream that ended there; 201 and 210, the displays.
export const rows = async () => (await state()).hostRows.filter(r => r.event === 'hostAction' && (r.values?.action === 201 || (r.values?.action === 200 && [244, 246, 266].includes(r.values.stage)) || r.values?.action === 210));
