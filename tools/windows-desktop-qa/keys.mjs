// A real keyboard of a phone at a real desktop (run.ps1; keys.ps1 is the program there, which takes keys as games do). The viewer sends each key
// exactly as the Android app does (../android-device-qa/keys.mjs), and the program has to get it in all three ways: raw input with the key's
// place on a keyboard, Windows' message, and the key found down while it is held. Then what a game's keyboard does: a key held for a while with
// Android's repeats, others beside it, the mouse at the same time. Twice: as the Host's own worker gives input to Windows, and with the mouse held
// (pointer-hold-v1), where its SYSTEM helper does.
//   node keys.mjs <origin> <control> <out folder> <port of keys.ps1>
// What this is not: a game of its own maker, and none that turns away what a program sends.
import { writeFileSync } from 'node:fs';
import { createConnection } from 'node:net';
import { join } from 'node:path';
import { everyKey, keypad, numLock } from '../android-device-qa/keys.mjs';
import { connect, oneDisplay, out, signIn, signOut, sleep, state, until } from './viewer.mjs';

const steps = [], facts = {}; let stream, W, H, frequency = 1e7;
async function step(name, run) {
  const began = performance.now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 1800); }
  row.ms = Math.round(performance.now() - began); console.log(`${(performance.now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, 'keys.json'), JSON.stringify({ steps, facts }, null, 1)); return row.ok;
}
const line = await until('the program at the desktop', 40_000, () => new Promise(done => { const s = createConnection({ host: '127.0.0.1', port: Number(process.argv[5]), noDelay: true }, () => done(s)); s.on('error', () => done(null)); }), 300).then(v => v.value);
let rest = '', waits = []; line.on('data', d => { const parts = (rest + d).split('\n'); rest = parts.pop(); for (const part of parts) waits.shift()?.(JSON.parse(part)); }); line.on('error', () => {});
const ask = text => new Promise(done => { waits.push(done); line.write(text + '\n'); });
const take = async () => (await ask('take')).events.map(([at, way, key, down, place, e0]) => ({ at: at / (frequency / 1e3), way, key, down: !!down, place, e0: !!e0 }));
const good = (value, ...tests) => { if (!tests.every(Boolean)) throw Error(JSON.stringify({ failed: tests.map((t, n) => t ? null : n).filter(n => n !== null), ...value })); return value; };
const key = (k, down) => stream.send({ type: 'input', event: 'key', vk: k.vk, scan: k.scan ?? 0, down, extended: !!k.extended });
const named = name => everyKey.find(k => k.name === name), hex = n => n.toString(16).toUpperCase();
// Raw input and the messages say Shift, Ctrl and Alt without their side; the place on the keyboard tells it.
const plain = vk => vk >= 0xA0 && vk <= 0xA5 ? 0x10 + (vk - 0xA0 >> 1) : vk;
const told = rows => rows.map(r => `${r.way} ${r.down ? '+' : '-'}${hex(r.key)}${r.way === 'look' ? '' : ':' + hex(r.place) + (r.e0 ? '*' : '')}`).join(' ');

async function open(name, options) {
  return step(`${name}: connect`, async () => {
    if (options) await until('the session before to be gone', 90_000, async () => (await state()).sessions.length === 0, 500);
    await oneDisplay(); stream = await connect(1600, 900, { audio: false, ...options }); W = stream.info.sourceWidth; H = stream.info.sourceHeight; const front = []; let asked = 0, last;
    await until('the program over the whole screen, with the keyboard', 15_000, async () => { const v = await ask('at'), whole = v.width === W && v.height === H; frequency = v.frequency; last = v; if (whole && v.over && performance.now() - asked > 1000) { asked = performance.now(); front.push((await ask('front')).over); } return whole && !v.over; }, 200).catch(error => { throw Error(`${error.message}; it said ${JSON.stringify({ last, asked: [W, H], front })}`); });
    if (options?.pointer) { stream.send({ type: 'pointer.hold', on: true }); await until('the first word of the mouse held', 20_000, () => stream.words?.length > 0, 50); await sleep(1500); }
    stream.send({ type: 'input', event: 'button', button: 'left', down: true, x: 0.5, y: 0.5 }); stream.send({ type: 'input', event: 'button', button: 'left', down: false, x: 0.5, y: 0.5 }); await sleep(500);
    return { source: [W, H], layout: (await ask('layout 00000409')).layout, ...(front.length ? { front } : {}) };
  });
}
// One key, down and up: what the program got of it in each way. A program that is kept for a moment by Windows (a full machine) reads the
// release late: it is waited for, up to half a second, and told as late. A release that never comes is a fault.
let late = [];
async function one(k, held = 40) {
  await take(); key(k, true); await sleep(held); key(k, false); await sleep(40);
  const rows = await take(), from = performance.now(), up = way => rows.some(r => r.way === way && !r.down); if (up('raw') && up('said')) return rows;
  while (performance.now() - from < 500) { await sleep(20); rows.push(...await take()); if (up('raw') && up('said')) { late.push(`${k.name ?? hex(k.vk)} ${Math.round(40 + performance.now() - from)} ms`); break; } }
  return rows;
}
// Whether it came as it was pressed. (Keys that only a Korean or Japanese layout knows have no key on this one: their place has to be right.)
function whole(k, rows, vk = plain(k.vk)) {
  const raw = rows.filter(r => r.way === 'raw'), look = rows.filter(r => r.way === 'look' && (r.key === k.vk || r.key === vk)), said = rows.filter(r => r.way === 'said');
  if (k.vk === 0x15 || k.vk === 0x19) return raw.length === 2 && raw[0].key === k.vk;
  if (k.scan && !raw.some(r => r.key === vk)) return raw.length === 2 && raw[0].down && !raw[1].down && raw.every(r => r.place === k.scan);
  return raw.length === 2 && raw[0].down && !raw[1].down && raw.every(r => r.key === vk && (r.place || k.vk === 0x13) && (!k.scan || r.place === k.scan)) && look.some(r => r.down) && !look.findLast(() => true).down && said.length === 2 && said[0].down && said.every(r => r.key === vk);
}
async function ways(name) {
  await step(`${name}: every key`, async () => {
    const bad = []; late = []; let count = 0; for (const k of everyKey) { if (k.windows) continue; count++; const rows = await one(k); if (!whole(k, rows)) bad.push(`${k.name} ${hex(k.vk)}: ${told(rows)}`); }
    await one(named('Caps Lock')); const over = (await ask('at')).over; return good({ count, bad: bad.slice(0, 12), wrong: bad.length, over, ...(late.length ? { late } : {}) }, !bad.length, !over);
  });
  await step(`${name}: the keypad with NumLock on and off`, async () => {
    const bad = []; for (const on of [true, false, true]) {
      if ((await ask('at')).numLock !== +on) await one(numLock); const stands = (await ask('at')).numLock; if (stands !== +on) bad.push(`NumLock stands ${stands}, not ${+on}`);
      for (const k of keypad) { const vk = on ? k.digit : k.without, rows = await one({ vk }); if (!whole({ vk }, rows)) bad.push(`${k.name} ${on ? 'on' : 'off'}: ${told(rows)}`); }
      // The keyboard's own NumLock is the other way round than the desktop's: the first key puts it right.
      const other = keypad[1], rows = await one({ vk: on ? other.without : other.digit }); if (!rows.some(r => r.way === 'raw' && r.down && r.key === (on ? other.without : other.digit))) bad.push(`${other.name} of a keyboard with the other NumLock: ${told(rows)}`);
    }
    return good({ bad: bad.slice(0, 10), wrong: bad.length }, !bad.length);
  });
  // W for three seconds as Android says it (after 400 ms again every 50 ms), Shift and D beside it for a part of it, jumps, and the mouse all the while.
  await step(`${name}: as in a game`, async () => {
    const w = named('W'), d = named('D'), shift = named('Left Shift'), space = named('Space'), ctrl = named('Left Ctrl'), reload = named('R'); await take(); const from = performance.now(), at = async ms => { const wait = from + ms - performance.now(); if (wait > 0) await sleep(wait); };
    let moving = true; const mouse = (async () => { for (let n = 0; moving; n++) { stream.send(name === 'helper' ? { type: 'input', event: 'moveRelative', dx: n % 2 ? 3 : -3, dy: 0 } : { type: 'input', event: 'move', x: 0.5 + (n % 20) / 200, y: 0.5 }); await sleep(8); } })();
    const again = (async () => { for (let ms = 400; ms < 2950; ms += 50) { await at(ms); key(w, true); } })();
    const press = async (k, ms, held) => { await at(ms); key(k, true); await at(ms + held); key(k, false); };
    key(w, true); await Promise.all([again, press(shift, 500, 1500), press(d, 700, 600), press(space, 1000, 80), press(space, 1400, 80), press(ctrl, 2200, 400), press(reload, 2300, 60)]); await at(3000); key(w, false); await sleep(200); moving = false; await mouse;
    const rows = await take(), look = vk => rows.filter(r => r.way === 'look' && r.key === vk), spans = vk => { const r = look(vk); return r.filter(v => v.down).map(v => Math.round((r.find(u => !u.down && u.at > v.at)?.at ?? NaN) - v.at)); };
    const v = { w: spans(0x57), shift: spans(0xA0), d: spans(0x44), space: spans(0x20), ctrl: spans(0xA2), r: spans(0x52), wAgain: rows.filter(r => r.way === 'raw' && r.key === 0x57 && r.down).length, wUp: rows.filter(r => r.way === 'raw' && r.key === 0x57 && !r.down).length };
    const near = (list, ...wanted) => list.length === wanted.length && list.every((ms, i) => Math.abs(ms - wanted[i]) < 120);
    return good(v, near(v.w, 3000), near(v.shift, 1500), near(v.d, 600), near(v.space, 80, 80), near(v.ctrl, 400), near(v.r, 60), v.wAgain > 40, v.wUp === 1);
  });
  // The phone's window loses the keyboard with keys held: the desktop has to be let go of them.
  await step(`${name}: let go with keys held`, async () => {
    await take(); for (const n of ['W', 'Left Shift', 'Right Alt']) key(named(n), true); await sleep(300); stream.send({ type: 'input.reset' }); await sleep(400);
    const rows = await take(), left = [0x57, 0xA0, 0xA5].filter(vk => rows.findLast(r => r.way === 'look' && r.key === vk)?.down !== false); return good({ left: left.map(hex), rows: told(rows.filter(r => r.way === 'raw')) }, !left.length);
  });
  // The Korean layout, where Right Alt is 한/영 and Right Ctrl 한자: a desktop makes that of the place, as of a keyboard of its own. (What Windows said on
  // a machine whose keyboard type is not Korean is a fact here, no verdict.)
  await step(`${name}: Right Alt and Right Ctrl with the Korean layout`, async () => {
    const { layout } = await ask('layout 00000412'); await sleep(500); const alt = await one(named('Right Alt')), ctrl = await one(named('Right Ctrl')); await ask('layout 00000409'); facts[`${name} Korean`] = { layout, rightAlt: told(alt), rightCtrl: told(ctrl) };
    return good(facts[`${name} Korean`], alt.some(r => r.way === 'raw' && r.place === 0x38 && r.e0), ctrl.some(r => r.way === 'raw' && r.place === 0x1D && r.e0));
  });
}
await step('signIn', signIn);
if (await open('worker')) await ways('worker'); await stream?.stop().catch(() => null);
if (await open('helper', { pointer: 'hold' })) await ways('helper'); await stream?.stop().catch(() => null);
await ask('quit').catch(() => null); line.destroy(); await signOut().catch(() => null);
process.exit(steps.every(s => s.ok) ? 0 : 1);
