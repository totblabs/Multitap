// The pen at a real desktop (run.ps1; pen.ps1 is the program there). The viewer says what a pen does (pen-input-v1), and the window at the
// desktop has to get a pen from Windows: where it is, whether it touches, how hard, how it leans, its side button and its eraser end. A
// drag over a plain list has to pan it, a pen that rests has to stay where it is (Windows lifts one it hears nothing of after half a second;
// the Host says it again), and a pen whose viewer lets go or vanishes has to be gone without a tap. Twice: as the Host's own worker gives it to Windows,
// and with the mouse held (pointer-hold-v1), where the Host's SYSTEM helper gives every input to Windows.
//   node pen.mjs <origin> <control> <out folder> <port of pen.ps1>
// Rows of `facts` are what Windows did where this test does not judge it.
import { writeFileSync } from 'node:fs';
import { execFile } from 'node:child_process';
import { createConnection } from 'node:net';
import { join } from 'node:path';
import { connect, oneDisplay, out, signIn, signOut, sleep, state, until } from './viewer.mjs';

const steps = [], facts = {}; let stream;
async function step(name, run) {
  const began = performance.now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 1500); }
  row.ms = Math.round(performance.now() - began); console.log(`${(performance.now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, 'pen.json'), JSON.stringify({ steps, facts, words: stream?.words, closed: stream?.closed }, null, 1)); return row.ok;
}
const line = await until('the program at the desktop', 40_000, () => new Promise(done => { const s = createConnection({ host: '127.0.0.1', port: Number(process.argv[5]), noDelay: true }, () => done(s)); s.on('error', () => done(null)); }), 300).then(v => v.value);
let rest = '', waits = []; line.on('data', d => { const parts = (rest + d).split('\n'); rest = parts.pop(); for (const part of parts) waits.shift()?.(JSON.parse(part)); }); line.on('error', () => {});
const ask = text => new Promise(done => { waits.push(done); line.write(text + '\n'); });
let frequency = 1e7;
// What the window got since the last look: a row for each message, the time in milliseconds.
const take = async () => { const v = await ask('take'); return { ...v, rows: v.events.map(([at, who, what, type, flags, x, y, penFlags, mask, pressure, tiltX, tiltY]) => ({ at: at / (frequency / 1e3), who, what, type, flags, x, y, penFlags, mask, pressure, tiltX, tiltY })) }; };
const short = rows => rows.slice(0, 16).map(r => `${r.who} ${r.what} ${r.type} 0x${r.flags.toString(16)} ${r.x},${r.y} pen ${r.penFlags}/${r.mask} ${r.pressure} ${r.tiltX},${r.tiltY}`);
const good = (value, ...tests) => { if (!tests.every(Boolean)) throw Error(JSON.stringify({ failed: tests.map((t, n) => t ? null : n).filter(n => n !== null), ...value })); return value; };
// Windows' names: the pointer is in range, touches, its second button, was cancelled; the pen's side button, its other end, erasing.
const inRange = 0x2, inContact = 0x4, second = 0x20, cancelled = 0x8000, barrelFlag = 1, inverted = 2, erasing = 4, penKind = 3;
let W = 0, H = 0;
// How often the beginning with the mouse held is tried in all (the first time with every stroke).
const rounds = 6;
const pen = (phase, x, y, extra = {}) => stream.send({ type: 'input', event: 'pen', phase, x: x / (W - 1), y: y / (H - 1), ...extra });
const pads = rows => rows.filter(r => r.who === 'pad'), pens = rows => rows.filter(r => r.type === penKind);
// What Windows made of a pen for a program that knows only a mouse: its buttons.
const clicks = rows => rows.filter(r => r.type === 0 && /^(left|right) /.test(r.what)).map(r => r.what);
// The Host's helper that gives input to Windows as SYSTEM: whether one runs now.
const helper = () => new Promise(done => execFile('powershell.exe', ['-NoProfile', '-Command', "@(Get-CimInstance Win32_Process -Filter \"Name='MultitapHost.exe'\" | Where-Object { $_.CommandLine -match '--system-input-v1' }).Count"], { windowsHide: true }, (error, text) => done(error ? -1 : Number(String(text).trim()))));

async function open(name, options) {
  return step(`${name}: connect`, async () => {
    await oneDisplay(); stream = await connect(1600, 900, { audio: false, pen: true, ...options });
    if (stream.answer.penInputProtocol !== 'pen-input-v1') throw Error('not granted: ' + JSON.stringify(Object.keys(stream.answer)));
    W = stream.info.sourceWidth; H = stream.info.sourceHeight; const front = [];
    let asked = 0; await until('the program over the whole screen', 15_000, async () => { const v = await ask('at'), whole = v.width === W && v.height === H; frequency = v.frequency; if (whole && v.over && performance.now() - asked > 1000) { asked = performance.now(); front.push(await ask('front')); } return whole && !v.over; }, 200);
    return { source: [W, H], firstPictureMs: stream.firstPictureMs, ...(front.length ? { front } : {}) };
  });
}

// The same steps for both ways the Host gives input to Windows.
async function strokes(name) {
  const x = Math.round(W * 0.7), y = Math.round(H * 0.5);
  await step(`${name}: in range`, async () => {
    await take(); pen('hover', x, y); await sleep(250); const one = await take(), first = pens(pads(one.rows)), there = first.findLast(r => r.what === 'update');
    pen('hover', x + 40, y - 30); await sleep(250); const two = await take(), then = pens(pads(two.rows)).findLast(r => r.what === 'update');
    facts[`${name} cursor follows a pen in range`] = two.x === x + 40 && two.y === y - 30; facts[`${name} digitizer`] = two.digitizer;
    return good({ first: short(first), cursor: [two.x, two.y] }, !!there, there && (there.flags & inRange) && !(there.flags & inContact), there && there.x === x && there.y === y, then && then.x === x + 40 && then.y === y - 30, !first.some(r => r.what === 'down'));
  });
  await step(`${name}: tap`, async () => {
    const at = [x - 100, y + 60]; await take(); pen('hover', ...at); await sleep(50); pen('down', ...at, { pressure: 0.5 }); await sleep(70); pen('up', ...at); const lifted = performance.now(); await sleep(350);
    // The click Windows makes of a tap. Windows Server 2022 made none within 350 ms of a connection's first tap in two runs of five (12-31): so it is waited for
    // up to 3 s, and how long it took is said; where none comes, a second tap says whether only the first one is lost.
    let rows = pads((await take()).rows), clickMs = 0, again; const lefts = () => rows.filter(r => r.what.startsWith('left')).length;
    while (lefts() < 2 && performance.now() - lifted < 3000) { await sleep(50); rows = rows.concat(pads((await take()).rows)); clickMs = Math.round(performance.now() - lifted); }
    if (lefts() < 2) { pen('down', ...at, { pressure: 0.5 }); await sleep(70); pen('up', ...at); await sleep(600); again = clicks(pads((await take()).rows)); }
    const down = rows.filter(r => r.what === 'down'), up = rows.filter(r => r.what === 'up'), left = rows.filter(r => r.what.startsWith('left'));
    return good({ events: short(rows.filter(r => r.what !== 'update')), ...(clickMs ? { clickMs } : {}), ...(again ? { again } : {}) }, down.length === 1 && down[0].type === penKind && (down[0].flags & (inRange | inContact)) === (inRange | inContact), down.length === 1 && down[0].x === at[0] && down[0].y === at[1], down.length === 1 && down[0].pressure === 512 && (down[0].mask & 1),
      up.length === 1 && up[0].type === penKind && !(up[0].flags & cancelled), left.length === 2 && left[0].what === 'left down' && left[1].what === 'left up', left.every(r => r.x === at[0] && r.y === at[1]));
  });
  await step(`${name}: pressure and lean`, async () => {
    const at = [x + 60, y + 90]; await take(); pen('hover', ...at, { tiltX: 30, tiltY: -20 }); await sleep(50); pen('down', ...at, { pressure: 0.25, tiltX: 30, tiltY: -20 }); await sleep(50);
    pen('move', at[0] + 20, at[1], { pressure: 1, tiltX: -45, tiltY: 10 }); await sleep(50); pen('move', at[0] + 40, at[1], { pressure: 0.75, tiltX: 0, tiltY: 0 }); await sleep(50); pen('up', at[0] + 40, at[1]); await sleep(150); pen('out', at[0] + 40, at[1]); await sleep(200);
    const all = pads((await take()).rows), rows = pens(all), down = rows.find(r => r.what === 'down'), hard = rows.find(r => r.what === 'update' && r.pressure === 1024), last = rows.findLast(r => r.what === 'update' && (r.flags & inContact)), left = all.some(r => r.what === 'leave');
    return good({ events: short(rows.filter((r, n) => r.what !== 'update' || n < 6)) }, !!down && down.pressure === 256 && down.tiltX === 30 && down.tiltY === -20 && (down.mask & 13) === 13, !!hard && hard.tiltX === -45 && hard.tiltY === 10 && hard.x === at[0] + 20, !!last && last.pressure === 768 && last.tiltX === 0 && last.tiltY === 0, left);
  });
  await step(`${name}: side button`, async () => {
    const at = [x - 40, y - 120]; await take(); pen('hover', ...at, { barrel: true }); await sleep(60); pen('down', ...at, { barrel: true, pressure: 0.5 }); await sleep(70); pen('up', ...at, { barrel: true }); await sleep(120); pen('hover', ...at); await sleep(300);
    const rows = pads((await take()).rows), down = rows.find(r => r.what === 'down'), right = rows.filter(r => r.what.startsWith('right') || r.what === 'menu').map(r => r.what);
    facts[`${name} side button tap`] = rows.filter(r => r.type === 0).map(r => r.what);
    return good({ events: short(rows.filter(r => r.what !== 'update')) }, !!down && down.type === penKind && (down.penFlags & barrelFlag) === barrelFlag, !!down && (down.flags & second) === second, right.includes('right down') && right.includes('right up'), !rows.some(r => r.what === 'left down'));
  });
  await step(`${name}: eraser end`, async () => {
    const at = [x + 120, y - 60]; await take(); pen('out', ...at); await sleep(100); pen('hover', ...at, { eraser: true }); await sleep(80); const near = pens(pads((await take()).rows)).findLast(r => r.what === 'update');
    pen('down', ...at, { eraser: true, pressure: 0.4 }); await sleep(70); pen('up', ...at, { eraser: true }); await sleep(100); pen('out', ...at); await sleep(250);
    const rows = pens(pads((await take()).rows)), down = rows.find(r => r.what === 'down');
    return good({ near: near && short([near]), events: short(rows.filter(r => r.what !== 'update')) }, !!near && (near.penFlags & (inverted | erasing)) === inverted, !!down && (down.penFlags & (inverted | erasing)) === (inverted | erasing));
  });
  // A drag over a plain list: Windows pans it, as it does under a real pen. With the side button it does not.
  await step(`${name}: a drag pans`, async () => {
    const was = await ask('list 100'), [l, t, r, b] = was.list, at = [Math.round((l + r) / 2), Math.round(t + (b - t) * 0.7)], drag = async extra => {
      pen('hover', ...at, extra); await sleep(40); pen('down', ...at, { pressure: 0.5, ...extra }); await sleep(20); for (let n = 1; n <= 24; n++) { pen('move', at[0], at[1] - n * 10, { pressure: 0.5, ...extra }); await sleep(15); }
      pen('up', at[0], at[1] - 240, extra); await sleep(60); pen('out', at[0], at[1] - 240); await sleep(700); return ask('at'); };
    await take(); const panned = await drag({}), rows = (await take()).rows; await ask('list 100'); const held = await drag({ barrel: true }); await take();
    facts[`${name} drag`] = { linePixels: was.line, from: was.top, to: panned.top, chosen: panned.chosen, withButton: { to: held.top, chosen: held.chosen }, list: [...new Set(rows.filter(r => r.who === 'list').map(r => r.what))] };
    return good(facts[`${name} drag`], was.top === 100, panned.top > 100 + 3, held.top === 100);
  });
  // A pen that rests: nothing comes from the viewer for 2.5 s. Windows lifts a pen it hears nothing of after half a second, so it stays
  // only because the Host says it again.
  await step(`${name}: a pen that rests stays`, async () => {
    const at = [x, y + 150]; await take(); pen('hover', ...at); await sleep(2500); const near = await take(), gone = pads(near.rows).filter(r => r.what === 'leave').length;
    pen('down', ...at, { pressure: 0.6 }); await sleep(2500); const held = pens(pads((await take()).rows)), lifted = held.filter(r => r.what === 'up').length, again = held.filter(r => r.what === 'update' && (r.flags & inContact)).length;
    pen('up', ...at); await sleep(300); const rows = pads((await take()).rows), up = rows.filter(r => r.what === 'up').length, left = rows.filter(r => r.what.startsWith('left')).map(r => r.what);
    facts[`${name} press and hold`] = { mouse: rows.filter(r => r.type === 0).map(r => r.what), saidAgainWhileHeld: again };
    return good({ leftRange: gone, liftedWhileHeld: lifted, up, left }, gone === 0, lifted === 0, up === 1);
  });
  await step(`${name}: out`, async () => {
    const at = [x, y + 150]; await take(); pen('out', ...at); await sleep(300); const rows = pads((await take()).rows);
    pen('move', ...at); pen('up', ...at); pen('out', ...at); pen('cancel', ...at); await sleep(300); const after = pens((await take()).rows);  // of a pen that is away: nothing, and the session goes on
    return good({ events: short(rows), after: after.length, live: stream.live() }, rows.some(r => r.what === 'leave'), after.length === 0);
  });
  await step(`${name}: a cancelled stroke`, async () => {
    const at = [x - 150, y]; await take(); pen('down', ...at, { pressure: 0.5 }); await sleep(60); pen('move', at[0] + 60, at[1], { pressure: 0.5 }); await sleep(60); pen('cancel', at[0] + 60, at[1]); await sleep(350);
    const moved = pads((await take()).rows), up = pens(moved).filter(r => r.what === 'up');
    pen('down', ...at, { pressure: 0.5 }); await sleep(80); pen('cancel', ...at); await sleep(350); const still = pads((await take()).rows);
    // A stroke that had moved may have begun a drag, which then ends; one given up at rest must not be a tap. No frame can say so to
    // Windows: the Host destroys its pen device, and the next pen is a new one.
    facts[`${name} cancelled after moving`] = clicks(moved); const stillUp = pens(still).filter(r => r.what === 'up');
    pen('hover', ...at); await sleep(60); pen('down', ...at, { pressure: 0.5 }); await sleep(50); pen('up', ...at); await sleep(150); pen('out', ...at); await sleep(500); const next = clicks(pads((await take()).rows));
    return good({ up: short(up), stillUp: short(stillUp), clicks: clicks(still), next }, up.length === 1 && (up[0].flags & cancelled) === cancelled, stillUp.length === 1 && (stillUp[0].flags & cancelled) === cancelled,
      moved.some(r => r.what === 'leave'), clicks(still).length === 0, next.join() === 'left down,left up');
  });
  // Two taps a hand's width of error apart: what Windows makes of them is its own rule for a pen.
  await step(`${name}: two taps`, async () => {
    const at = [x + 150, y + 30], tap = async (px, py) => { pen('down', px, py, { pressure: 0.5 }); await sleep(50); pen('up', px, py); };
    await take(); pen('hover', ...at); await sleep(60); await tap(...at); await sleep(150); await tap(at[0] + 5, at[1] + 4); await sleep(150); pen('out', at[0] + 5, at[1] + 4); await sleep(500);
    const rows = pads((await take()).rows), mouse = rows.filter(r => r.type === 0).map(r => r.what); facts[`${name} two taps 6 pixels apart`] = mouse;
    return good({ mouse }, pens(rows).filter(r => r.what === 'down').length === 2, pens(rows).filter(r => r.what === 'up').length === 2);
  });
  await step(`${name}: the viewer lets go`, async () => {
    const at = [x, y - 150]; await take(); pen('down', ...at, { pressure: 0.5 }); await sleep(150); stream.send({ type: 'input.reset' });
    const got = [], ms = (await until('the pen to be lifted', 3000, async () => { got.push(...pads((await take()).rows)); return got.some(r => r.what === 'up' || r.what === 'leave'); }, 50)).ms;
    await sleep(700); const tail = (await take()).rows, later = pens(tail).filter(r => r.what !== 'leave' && r.what !== 'up').length; got.push(...pads(tail));  // nothing says it again
    return good({ ms, later, clicks: clicks(got) }, later === 0, clicks(got).length === 0);  // and what it had begun is no tap
  });
}

// The viewer is gone without a word while its pen is down: the pen is lifted and nothing says it again. The server keeps such a session
// for a viewer that comes back; the desktop is free for the next one only when that is over.
const vanishes = name => step(`${name}: the viewer vanishes`, async () => {
  const at = [Math.round(W * 0.7), Math.round(H * 0.3)]; await take(); pen('down', ...at, { pressure: 0.5 }); await sleep(200); stream.ws.terminate();
  const got = [], ms = (await until('the pen to be lifted', 8000, async () => { got.push(...pads((await take()).rows)); return got.some(r => r.what === 'up' || r.what === 'leave'); }, 100)).ms; await sleep(1500);
  const tail = (await take()).rows, later = pens(tail).filter(r => r.what !== 'leave' && r.what !== 'up').length; got.push(...pads(tail));
  const goneMs = (await until('the session to be gone', 90_000, async () => (await state()).sessions.length === 0, 500)).ms;
  return good({ ms, later, clicks: clicks(got), goneMs }, later === 0, clicks(got).length === 0);
});

await step('signIn', signIn);
// As the Host's worker gives it to Windows (an administrator's session with ordinary windows in front).
if (await open('worker')) {
  facts['worker helper runs'] = await helper();
  await strokes('worker');
  await vanishes('worker');
}
// With the mouse held: from the first `pointer.hold on` the Host's SYSTEM helper gives every input of the stream to Windows.
if (await open('helper', { pointer: 'hold' })) {
  const place = (px, py) => stream.send({ type: 'input', event: 'move', ...stream.at(px / (W - 1), py / (H - 1)) });
  const word = (what, limit, fits) => until(what, limit, () => stream.live() && stream.words?.length && fits(stream.words.at(-1)) && stream.words.at(-1), 5);
  // What Windows said of the cursor at each place (pen.ps1: flags, a picture, which of Windows' own, the window holds the mouse), in runs of the same; and
  // the Host's words meanwhile, each with the milliseconds since the first place. Where Windows has no cursor at the last place (flags 0: on
  // Windows 11 it has none for a while when the mouse follows a pen), the mouse goes on for up to eight seconds: awayMs is when it had one.
  const runs = list => list.reduce((all, s) => { if (all.at(-1)?.[0] === s) all.at(-1)[1]++; else all.push([s, 1]); return all; }, []).map(([s, n]) => `${n}x${s}`).join(' ');
  const places = async count => {
    const wrong = [], cursors = [], from = stream.words?.length ?? 0, began = Number(process.hrtime.bigint()) / 1e6, before = (await ask('at')).cursor;
    for (let n = 0; n < count; n++) { const px = 200 + n * 97 % (W - 400), py = 150 + n * 61 % (H - 300); place(px, py); await sleep(120); const v = await ask('at'); cursors.push((v.cursor ?? []).join('')); if (v.x !== px || v.y !== py) wrong.push({ wanted: [px, py], was: [v.x, v.y] }); }
    const since = () => Math.round(Number(process.hrtime.bigint()) / 1e6 - began), away = cursors.some(c => c[0] === '0'); let awayMs = away && cursors.at(-1)[0] !== '0' ? cursors.findLastIndex(c => c[0] === '0') * 120 + 240 : null;
    for (let n = count; away && awayMs === null && since() < 9500; n++) { place(200 + n * 97 % (W - 400), 150 + n * 61 % (H - 300)); await sleep(120); if (((await ask('at')).cursor ?? [])[0] !== 0) awayMs = since(); }
    const said = (stream.words ?? []).slice(from).map(w => `${w.movement ? 'movement' : 'places'}@${Math.round(w.at - began)}`);
    return { count, exact: count - wrong.length, cursorBefore: (before ?? []).join(''), cursors: runs(cursors), ...(away ? { awayMs: awayMs ?? 'over 9500' } : {}), ...(said.length ? { said } : {}), ...(wrong.length ? { wrong: wrong.slice(0, 4) } : {}) };
  };
  if (await step('helper: the mouse is held', async () => {
    if (stream.answer.pointerHoldProtocol !== 'pointer-hold-v1') throw Error('not granted: ' + JSON.stringify(Object.keys(stream.answer)));
    stream.send({ type: 'pointer.hold', on: true }); const first = await word('the first word', 20_000, () => true); await sleep(1500);
    const runs = await until('the helper', 10_000, async () => (await helper()) > 0 && 1, 500).then(() => true, () => false), v = await places(12);
    return good({ wordMs: first.ms, helperRuns: runs, device: stream.words.at(-1).device, ...v }, runs, v.exact >= v.count - 1);
  })) {
    await strokes('helper');
    // The mouse after the pen: its places are exact again, and the Host has not taken the pen for a program that moves the pointer.
    await step('helper: the mouse after the pen', async () => { await sleep(500); const v = await places(12), last = stream.words.at(-1); facts['helper words'] = stream.words.length; return good({ ...v, movement: last.movement }, v.exact >= v.count - 1, last.movement !== true); });
  }
  if (!stream.closed) await vanishes('helper');
  // The same beginnings again, to count them: a connection that follows one whose pen vanished while it touched, with the mouse held from
  // its start (in the run of 12-31 01:21 the pointer went 2.5 times too far there, once in five: the Host had taken the cursor for hidden);
  // and in that connection, twice, the mouse after a pen that was let go while it touched. Each row says what Windows said of the cursor.
  // Every other time the mouse comes as a tablet's does: a pen is used first, and the hold is asked for with the mouse's first place, so that
  // the Host starts its helper for the mouse at that moment (a program that starts shows Windows' cursor with the ring unless it is started
  // without, and Windows 11 has no cursor at all for as long when the mouse follows a pen: 4.5 s in the runs of 12-31 02:46).
  for (let round = 2; round <= rounds; round++) {
    if (!await open(`again ${round}`, { pointer: 'hold' })) break;
    if (round % 2) await step(`again ${round}: the mouse comes with its hold after a pen`, async () => {
      const at = [Math.round(W * 0.6), Math.round(H * 0.4)]; pen('hover', ...at); await sleep(60); pen('down', ...at, { pressure: 0.5 }); await sleep(80); pen('up', ...at); await sleep(60); pen('out', ...at); await sleep(400);
      stream.send({ type: 'pointer.hold', on: true }); const v = await places(12), first = await word('the first word', 20_000, () => true), last = stream.words.at(-1);
      return good({ wordMs: first.ms, ...v, movement: last.movement }, v.exact >= v.count - 1, last.movement !== true, !(stream.words ?? []).some(w => w.movement));
    });
    else await step(`again ${round}: the mouse is held`, async () => {
      stream.send({ type: 'pointer.hold', on: true }); const first = await word('the first word', 20_000, () => true); await sleep(1500);
      const v = await places(12); return good({ wordMs: first.ms, ...v }, v.exact >= v.count - 1);
    });
    for (let n = 1; n <= 2 && !stream.closed; n++) await step(`again ${round}: the mouse after a pen let go (${n})`, async () => {
      const at = [Math.round(W * 0.6), Math.round(H * 0.6)]; pen('hover', ...at); await sleep(60); pen('down', ...at, { pressure: 0.5 }); await sleep(150); stream.send({ type: 'input.reset' }); await sleep(1200);
      const v = await places(12), last = stream.words.at(-1); return good({ ...v, movement: last.movement }, v.exact >= v.count - 1, last.movement !== true);
    });
    if (stream.closed) break; await vanishes(`again ${round}`);
  }
}
line.write('quit\n'); await step('signOut', signOut);
console.log('facts ' + JSON.stringify(facts)); process.exit(steps.every(s => s.ok) ? 0 : 1);
