// The mouse lock at a real desktop (run.ps1; hold.ps1 is the program there). The viewer keeps a pointer of its own and names the place it
// is at (pointer-hold-v1): the desktop's pointer has to come there with the Host's USB mouse, a click to go down exactly there, and a
// program that hides the cursor, puts it back or keeps it on a spot to get movement, count for count. Afterwards the lock as it was before
// this (movement, the cursor drawn into the picture), on the same desktop, for the times.
//   node hold.mjs <origin> <control> <out folder> <port of hold.ps1>
// On Windows Server the Host brings no USB mouse (its driver is for workstation Windows): the same places, clicks and movement arrive
// by injection there, and the Host says so. LOCK_USB=yes: this Host has to bring it (a trial Host that takes the driver there too). Only then
// the games that take nothing but a mouse are played ('game own', 'game drops').
import { writeFileSync } from 'node:fs';
import { createConnection } from 'node:net';
import { join } from 'node:path';
import { act, connect, oneDisplay, out, signIn, signOut, sleep, until } from './viewer.mjs';

const steps = [], times = {}; let stream;
async function step(name, run) {
  const began = performance.now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 900); }
  row.ms = Math.round(performance.now() - began); console.log(`${(performance.now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, 'hold.json'), JSON.stringify({ steps, times, words: stream?.words, closed: stream?.closed }, null, 1)); return row.ok;
}
// Both programs read Windows' own counter: one time in milliseconds for both.
const now = () => Number(process.hrtime.bigint()) / 1e6, mouse = 'VID_1209&PID_0002';
const line = await until('the program at the desktop', 40_000, () => new Promise(done => { const s = createConnection({ host: '127.0.0.1', port: Number(process.argv[5]), noDelay: true }, () => done(s)); s.on('error', () => done(null)); }), 300).then(v => v.value);
let rest = '', waits = []; line.on('data', d => { const parts = (rest + d).split('\n'); rest = parts.pop(); for (const part of parts) waits.shift()?.(JSON.parse(part)); }); line.on('error', () => {});
const ask = text => new Promise(done => { waits.push(done); line.write(text + '\n'); });
let frequency = 1e7; const ms = ticks => ticks / (frequency / 1e3);
const take = async () => { const v = await ask('take'); return { pause: { at: ms(v.pause[0]), ms: +ms(v.pause[1]).toFixed(1) }, starve: { at: ms(v.starve[0]), ms: +ms(v.starve[1]).toFixed(1) }, trace: v.trace.map(([at, x, y]) => ({ at: ms(at), x, y })), events: v.events.map(([at, what, x, y, data]) => ({ at: ms(at), what, x, y, data })), moves: v.moves.map(([at, x, y]) => ({ at: ms(at), x, y })), mice: v.mice, own: Object.entries(v.mice).filter(([name]) => name.toUpperCase().includes(mouse)).reduce((sum, [, m]) => { for (const k in m) sum[k] = (sum[k] ?? 0) + m[k]; return sum; }, { reports: 0, x: 0, y: 0, wheel: 0, down: 0, up: 0 }) }; };
// Two of them, one behind the other, as one.
const both = (a, b) => { const sum = (p = {}, q = {}) => Object.fromEntries([...new Set([...Object.keys(p), ...Object.keys(q)])].map(k => [k, (p[k] ?? 0) + (q[k] ?? 0)])), longer = (p, q) => p.ms >= q.ms ? p : q;
  return { pause: longer(a.pause, b.pause), starve: longer(a.starve, b.starve), trace: [...a.trace, ...b.trace], events: [...a.events, ...b.events], moves: [...a.moves, ...b.moves], own: sum(a.own, b.own), mice: Object.fromEntries([...new Set([...Object.keys(a.mice), ...Object.keys(b.mice)])].map(k => [k, sum(a.mice[k], b.mice[k])])) }; };
const middle = all => { const s = [...all].sort((a, b) => a - b); const at = share => +(s[Math.min(s.length - 1, Math.floor(s.length * share))] ?? NaN).toFixed(2); return { middle: at(0.5), p95: at(0.95), most: at(1) }; };
// Every run draws the same places.
let seed = 20261228; const draw = n => { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 2147483648 * n); };
let plugged = process.env.LOCK_USB === 'yes';  // the Host's USB mouse is there
let W = 0, H = 0; const input = value => stream.send({ type: 'input', ...value }), place = (x, y) => stream.at(x / (W - 1), y / (H - 1));
const move = (x, y) => input({ event: 'move', ...place(x, y) }), button = (down, at) => input({ event: 'button', button: 'left', down, ...(at ? place(...at) : {}) });
const word = (what, limit, fits) => until(what, limit, () => stream.live() && stream.words?.length && fits(stream.words.at(-1)) && stream.words.at(-1), 5);
// Waits to the time asked for (a timer of Windows is up to 16 ms late).
const at = async due => { while (now() < due) await new Promise(done => due - now() > 20 ? setTimeout(done, due - now() - 18) : setImmediate(done)); };

// One place after the other: when the desktop's pointer was exactly there, and stayed until the next one.
async function places(count, gap, go = move) {
  await take(); const rows = []; let due = now() + 5;
  for (let n = 0; n < count; n++) { await at(due); const x = draw(W), y = draw(H); rows.push({ x, y, at: now() }); go(x, y); due += gap; }
  await at(due); const { trace, own, mice } = await take(), late = [], missed = [];
  for (const [n, row] of rows.entries()) {
    const until = rows[n + 1]?.at ?? Infinity, there = trace.find(t => t.at >= row.at && t.at < until && t.x === row.x && t.y === row.y), end = trace.findLast(t => t.at < until);
    if (there && end.x === row.x && end.y === row.y) late.push(there.at - row.at); else missed.push({ wanted: [row.x, row.y], was: end && [end.x, end.y] });
  }
  return { count, exact: late.length, ms: middle(late), reports: own.reports, injected: mice.injected?.reports ?? 0, ...(missed.length ? { missed: missed.slice(0, 5) } : {}) };
}
// A click right behind its place: where it went down, how long after it was sent, and with which mouse.
// Where a report of the USB mouse comes more than 8 ms late (these machines are busy) the click goes right behind it and is a pixel beside its place.
async function clicks(count, usb = plugged) {
  const late = [], wrong = []; let beside = 0; await take();
  for (let n = 0; n < count; n++) {
    const x = draw(W), y = draw(H), from = now(); move(x, y); button(true, [x, y]); button(false, [x, y]); await sleep(70);
    const { events, own, mice } = await take(), [down, up] = [events.find(e => e.what === 'left down'), events.find(e => e.what === 'left up')], by = usb ? own : mice.injected;
    if (down && up && down.x === x && down.y === y && up.x === x && up.y === y && by?.down === 1 && by.up === 1) late.push(down.at - from);
    else if (usb && events.length === 2 && down && up && by?.down === 1 && by.up === 1 && [down, up].every(e => Math.abs(e.x - x) <= 1 && Math.abs(e.y - y) <= 1)) { beside++; late.push(down.at - from); }
    else wrong.push({ wanted: [x, y], events, mice });
  }
  return { count, exact: late.length - beside, beside, ms: middle(late), ...(wrong.length ? { wrong: wrong.slice(0, 3) } : {}) };
}
// A hand's movement, a place every `every` ms: how far the desktop's pointer is behind the place that was named last.
async function curve(seconds, every) {
  await take(); const rows = [], count = Math.round(seconds * 1000 / every); let due = now() + 5;
  for (let n = 0; n < count; n++) { await at(due); const t = n * every / 1000, x = Math.round(W / 2 + W * 0.4 * Math.sin(2 * Math.PI * t / 1.9)), y = Math.round(H / 2 + H * 0.4 * Math.sin(2 * Math.PI * t / 1.3)); rows.push({ x, y, at: now() }); move(x, y); due += every; }
  await sleep(150); const { trace, own } = await take(), late = [];
  for (const [n, row] of rows.entries()) { if (rows[n - 1]?.x === row.x && rows[n - 1]?.y === row.y) continue; const there = trace.find(t => t.at >= row.at && t.at < row.at + 100 && t.x === row.x && t.y === row.y); if (there) late.push(there.at - row.at); }
  const end = trace.at(-1), last = rows.at(-1); return { places: rows.length, reachedExactly: late.length, ms: middle(late), reports: own.reports, end: end?.x === last.x && end?.y === last.y };
}
// Movement: every count arrives, in order with what is beside it. Movements that waited may have come as one; what is missing is told with those around it.
async function movement(count) {
  await take(); const sent = []; let x = 0, y = 0, due = now() + 5; for (let n = 0; n < count; n++) { await at(due); const dx = draw(41) - 20 || 1, dy = draw(31) - 15; x += dx; y += dy; sent.push({ at: now(), x: dx, y: dy }); input({ event: 'moveRelative', dx, dy }); due += 4; }
  button(true); await sleep(40); button(false); input({ event: 'wheel', delta: 120 }); await sleep(200); const { own, mice, moves } = await take(), missing = [];
  for (let n = 0, m = 0; n < sent.length && missing.length < 3; n++) {
    let a = 0, b = 0, k = n; do { a += sent[k].x; b += sent[k].y; k++; } while (m < moves.length && (moves[m].x !== a || moves[m].y !== b) && k < sent.length && k < n + 60);
    if (m < moves.length && moves[m].x === a && moves[m].y === b) { m++; n = k - 1; } else missing.push({ n, sent: sent.slice(Math.max(0, n - 2), n + 6).map(s => [+(s.at - sent[0].at).toFixed(1), s.x, s.y]), came: moves.slice(Math.max(0, m - 2), m + 6).map(s => [+(s.at - sent[0].at).toFixed(1), s.x, s.y]) });
  }
  const by = plugged ? own : mice.injected, sound = by?.x === x && by.y === y && by.down === 1 && by.up === 1 && by.wheel === 120; return { sound, sent: [x, y], arrived: by, ...(sound ? {} : { missing, mice }) };
}
const good = (value, ...tests) => { if (!tests.every(Boolean)) throw Error(JSON.stringify(value)); return value; };

await step('signIn', signIn); await step('oneDisplay', oneDisplay);
const front = [];
if (await step('connect', async () => {
  stream = await connect(1600, 900, { audio: false, pointer: 'hold' }); if (stream.answer.pointerHoldProtocol !== 'pointer-hold-v1') throw Error('not granted: ' + JSON.stringify(Object.keys(stream.answer))); W = stream.info.sourceWidth; H = stream.info.sourceHeight;
  // Another window over it would get the clicks and hide the cursor's look: that is no fault of the Host. The program's window is then brought
  // to the front, once a second at most, and the step says how it stood before (`front`); one that stays covered fails it with the other's name.
  let over = '', asked = 0; await until('the program over the whole screen', 10_000, async () => { const v = await ask('at'), whole = v.width === W && v.height === H; frequency = v.frequency; over = v.over; if (whole && over && performance.now() - asked > 1000) { asked = performance.now(); front.push(await ask('front')); } return whole && !over; }, 200).catch(error => { throw over ? Error(`another window lies over the test's: ${over} ${JSON.stringify(front)}`) : error; }); const before = now(), there = ms((await ask('at')).now), after = now();
  if (there < before - 1 || there > after + 1) throw Error(`two clocks: ${before} ${there} ${after}`); button(true, [W / 2, H / 2]); button(false, [W / 2, H / 2]); await sleep(500); return { source: [W, H], firstPictureMs: stream.firstPictureMs, ...(front.length ? { front } : {}) };
})) {
  // The first time the mouse is held: the Host starts its helper and plugs its USB mouse in, and the picture has to go on meanwhile. So has
  // the pointer, because the hand does (a place every 8 ms), and a click where it stands, in the moment the USB mouse is there, is one click.
  await step('first hold', async () => {
    await ask('moving on'); await stream.pictures(60, 15_000); const quiet = stream.rate(1000), rows = []; await take(); const from = now(), frames = performance.now(); stream.send({ type: 'pointer.hold', on: true });
    let more = true, n = 0; const hand = async () => { let due = now(); while (more) { await at(due += 8); const t = n++ * 0.008, x = Math.round(W / 2 + W * 0.4 * Math.sin(2 * Math.PI * t / 1.9)), y = Math.round(H / 2 + H * 0.4 * Math.sin(2 * Math.PI * t / 1.3)); rows.push({ x, y, at: now() }); move(x, y); } };
    let moving = hand(); const stop = async () => { more = false; await moving; }, first = await word('the first word', 15_000, () => true), mine = stream.words.length, device = await word('the USB mouse', plugged ? 60_000 : 5000, w => w.device).catch(async error => { if (plugged) { await stop(); throw error; } }); plugged = !!device;
    await stop(); const clicked = now(); button(true); button(false); await sleep(120); const again = rows.length; more = true; moving = hand(); await sleep(1500); await stop(); const busy = stream.rate(performance.now() - frames); await ask('moving off'); await sleep(100);
    // The longest time the pointer stood far from the hand's place: from when, seen from the first word with the USB mouse.
    const { trace, events, own, mice, pause, starve } = await take(), since0 = device?.value.at ?? from, when = t => Math.round(t - since0);
    // How long the hand itself stood, and the pictures: this program and the server are ordinary ones, and Windows is taking up a new device.
    let own_ = { ms: 0 }; rows.forEach((row, i) => { const ms = i && i !== again ? Math.round(row.at - rows[i - 1].at) : 0; if (ms > own_.ms) own_ = { ms, from: when(rows[i - 1].at) }; });
    const shift = now() - performance.now(), seen = stream.times.map(t => t + shift).filter(t => t > from); let dark = { ms: 0 }; seen.forEach((t, i) => { if (i && t - seen[i - 1] > dark.ms) dark = { ms: Math.round(t - seen[i - 1]), from: when(seen[i - 1]) }; }); let since = null, away = { ms: 0 }; for (const [i, row] of rows.entries()) { const next = rows[i + 1]?.at ?? row.at + 8, stood = trace.findLast(t => t.at < next), far = !stood || Math.max(Math.abs(stood.x - row.x), Math.abs(stood.y - row.y)) > 60; if (!far) since = null; else { since ??= row.at; if (next - since > away.ms) away = { ms: Math.round(next - since), from: Math.round(since - (device?.value.at ?? from)) }; } }
    const down = events.filter(e => e.what === 'left down').length, up = events.filter(e => e.what === 'left up').length, v = { wordMs: first.ms, usbMouse: plugged, mouseMs: device && Math.round(device.value.at - from), words: mine, before: quiet, during: busy, away, windowsPause: { ms: pause.ms, from: when(pause.at) }, processor: { ms: starve.ms, from: when(starve.at) }, hand: own_, pictures: dark, click: { down, up, byUsb: own.down, at: Math.round(clicked - from) }, own, injected: mice.injected };
    const all = away.ms < 400 && dark.ms >= away.ms && dark.from <= away.from + away.ms && dark.from + dark.ms >= away.from; return good({ ...v, ...(all ? { allStood: true } : {}) }, busy.longestGapMs < 1000, down === 1, up === 1, away.ms < 100 || away.ms < pause.ms + 60 || all);
  });
  await step('places', async () => { const v = times.places = await places(200, 40); return good(v, v.exact === v.count, (plugged ? v.injected : v.reports) === 0); });
  await step('corners', async () => { const wrong = []; for (const [x, y] of [[0, 0], [W - 1, 0], [0, H - 1], [W - 1, H - 1], [1, 1], [W - 2, H - 2], [0, 7], [31, 0]]) { move(x, y); await sleep(50); const v = await ask('at'); if (v.x !== x || v.y !== y) wrong.push([[x, y], [v.x, v.y]]); } return good({ wrong }, !wrong.length); });
  await step('clicks', async () => { const v = times.clicks = await clicks(100); return good(v, v.exact + v.beside === v.count, v.beside <= 3); });
  // The wheel, upright and sideways: whole steps are the USB mouse's, a touchpad's fine ones are injected where it has brought the pointer. Each comes once, as it was sent, at its place.
  await step('wheel', async () => {
    const wrong = [], all = []; await sleep(100); await take();
    for (const horizontal of [false, true]) for (const delta of [120, -240, 40, -30, 7]) {
      const x = draw(W), y = draw(H), sent = now(); input({ event: 'wheel', delta, ...(horizontal ? { horizontal } : {}), ...place(x, y) }); await sleep(80); let got = await take();
      // Not there yet: it is waited for, and the result says who stood still. Twice the turns behind the first one came 0.4 to 0.9 s late, all at once, and nothing said whose doing
      // that was (52707339871, 53277341249). A thread of its own looks at the pointer: 'pointer' is when the Host had brought the turn in, 'window' when this program got it.
      if (!got.events.length) {
        for (const end = now() + 3000; !got.events.length && now() < end;) { await sleep(15); got = both(got, await take()); } const since = v => v && Math.round(v.at - sent);
        wrong.push({ horizontal, delta, late: { pointer: since(got.trace.find(v => v.x === x && v.y === y)), window: since(got.events[0]), windowsPause: got.pause.ms, processor: got.starve.ms } });
      }
      const { events, own, mice } = got, byUsb = plugged && delta % 120 === 0, sum = events.reduce((all, e) => all + e.data, 0); all.push([horizontal ? 'sideways' : 'wheel', delta, sum]);
      if (!events.length || sum !== delta || !events.every(e => e.what === (horizontal ? 'sideways' : 'wheel') && Math.max(Math.abs(e.x - x), Math.abs(e.y - y)) <= (plugged ? 1 : 0)) || !!mice.injected === byUsb || (plugged && !own.reports)) wrong.push({ horizontal, delta, wanted: [x, y], events, own, injected: mice.injected });
    }
    return good({ all, ...(wrong.length ? { wrong: wrong.slice(0, 3) } : {}) }, !wrong.length);
  });
  await step('drag', async () => {
    await take(); const from = [draw(W), draw(H)], to = [draw(W), draw(H)]; move(...from); button(true, from); let due = now(); for (let n = 1; n <= 60; n++) { await at(due += 4); move(Math.round(from[0] + (to[0] - from[0]) * n / 60), Math.round(from[1] + (to[1] - from[1]) * n / 60)); } button(false, to); await sleep(150);
    // Each at its place, or a pixel beside it where a report was late (clicks, above).
    const { events, own, mice } = await take(), by = plugged ? own : mice.injected, down = events.find(e => e.what === 'left down'), up = events.find(e => e.what === 'left up'), beside = [[down, from], [up, to]].map(([e, at]) => Math.max(Math.abs(e?.x - at[0]), Math.abs(e?.y - at[1])));
    return good({ from, to, down: [down?.x, down?.y], up: [up?.x, up?.y], beside, by }, beside.every(n => n <= (plugged ? 1 : 0)), by?.down === 1, by?.up === 1);
  });
  for (const every of [4, 2]) await step(`curve ${every} ms`, async () => { const v = times[`curve${every}`] = await curve(4, every); return good(v, v.end); });
  // What games do with the pointer. Each time the Host says so, movement arrives whole, and places come back with the cursor.
  for (const how of ['hide', 'centre', 'spot']) await step(`game ${how}`, async () => {
    await ask('mode ' + how); const from = now(); let more = true; const shaking = (async () => { while (more) { move(W / 2 + draw(200) - 100, H / 2 + draw(200) - 100); await sleep(8); } })();
    const told = await word('movement', 5000, w => w.movement).finally(() => { more = false; }); await shaking; await sleep(100); const v = { toldMs: Math.round(told.value.at - from), ...await movement(300) };
    const back = now(); await ask('mode places'); if (how !== 'hide') for (let n = 0; n < 40 && stream.words.at(-1).movement; n++) { input({ event: 'moveRelative', dx: 5, dy: 3 }); await sleep(25); }
    const again = await word('places again', 5000, w => !w.movement); const p = await ask('at'); v.backMs = Math.round(again.value.at - back); v.word = [Math.round(again.value.x * (W - 1)), Math.round(again.value.y * (H - 1))]; v.pointer = [p.x, p.y]; v.after = await places(20, 40);
    return good(v, v.sound, v.after.exact === 20);
  });
  await step('game room', async () => { await ask('mode room'); await sleep(200); move(W / 2, H / 2); const told = await word('the room', 5000, w => !w.movement && w.right - w.left < 0.9); const { left, top, right, bottom } = told.value; await ask('mode places'); await word('the whole picture', 5000, w => w.right - w.left > 0.99); return { ms: told.ms, room: [left * (W - 1), top * (H - 1), right * (W - 1), bottom * (H - 1)].map(Math.round) }; });
  // A game with a pointer of its own, which it moves by what the mouse says at its own speed, and puts Windows' there at every frame. Nobody tells
  // the Host: it sees by the pointer that no place can be kept there. Then movement goes on, count for count, through strokes and rests, until the
  // program lets the pointer be and some strokes in a row end where Windows takes them: three, and twelve where that was so a moment ago.
  if (plugged) for (const speed of [0.3, 1.7]) await step(`game own ${speed}`, async () => {
    move(W / 2, H / 2); await sleep(100); const from = now(); await ask('mode own ' + speed); let more = true; const hand = (async () => { let due = now(); for (let n = 0; more; n++) { await at(due += 4); const t = n * 0.004; move(Math.round(W / 2 + W * 0.3 * Math.sin(2 * Math.PI * t / 1.9)), Math.round(H / 2 + H * 0.3 * Math.sin(2 * Math.PI * t / 1.3))); } })();
    const told = await word('movement', 5000, w => w.movement).finally(() => { more = false; }); await hand; await sleep(100); const v = { toldMs: Math.round(told.value.at - from), ...await movement(300) }, words = stream.words.length;
    const stroke = async (dx, dy) => { let due = now(); for (let n = 0; n < 40; n++) { await at(due += 4); input({ event: 'moveRelative', dx, dy }); } await sleep(70); };
    for (let n = 0; n < 24; n++) await stroke(n % 2 ? 9 : -9, n % 4 < 2 ? 5 : -5); v.changes = stream.words.length - words;
    const back = now(); await ask('mode places'); v.strokes = 0; for (; v.strokes < 40 && stream.words.at(-1).movement; v.strokes++) await stroke(v.strokes % 2 ? 7 : -7, v.strokes % 2 ? 3 : -3); const again = await word('places again', 3000, w => !w.movement); v.backMs = Math.round(again.value.at - back); v.after = await places(20, 40);
    return good(v, v.sound, v.toldMs < 1500, v.changes === 0, v.after.exact === 20);
  });
  // A game that drops what a program injects of the mouse, without a word. The lock begins in it, and all of it comes by the USB mouse.
  if (plugged) await step('game drops', async () => {
    stream.send({ type: 'pointer.hold', on: false }); await sleep(100); await ask('mode drop'); const was = stream.words.length; stream.send({ type: 'pointer.hold', on: true }); await until('the word', 5000, () => stream.words.length > was && stream.words.at(-1).device, 2);
    const v = { places: await places(100, 40), clicks: await clicks(40), dropped: (await ask('mode places')).dropped }; return good(v, v.places.exact === 100, v.clicks.exact + v.clicks.beside === 40, v.dropped === 0);
  });
  // A program that lets no movement through to the pointer. Nobody tells the Host why the pointer does not follow the hand: after half a second
  // movement goes on instead of places, and places come back once the pointer goes with the strokes again.
  if (plugged) await step('game keeps', async () => {
    stream.send({ type: 'pointer.hold', on: false }); await sleep(100); const was = stream.words.length; stream.send({ type: 'pointer.hold', on: true }); await until('the word', 5000, () => stream.words.length > was && stream.words.at(-1).device, 2);
    move(W / 2, H / 2); await sleep(100); await ask('mode keep'); const from = now(); let more = true; const hand = (async () => { let due = now(); for (let n = 0; more; n++) { await at(due += 4); const t = n * 0.004; move(Math.round(W / 2 + W * 0.3 * Math.sin(2 * Math.PI * t / 1.9)), Math.round(H / 2 + H * 0.3 * Math.sin(2 * Math.PI * t / 1.3))); } })();
    const told = await word('movement', 5000, w => w.movement).finally(() => { more = false; }); await hand; await sleep(100); const stood = await ask('at'), v = { toldMs: Math.round(told.value.at - from), stood: [stood.x, stood.y], ...await movement(300) };
    const stroke = async (dx, dy) => { let due = now(); for (let n = 0; n < 40; n++) { await at(due += 4); input({ event: 'moveRelative', dx, dy }); } await sleep(70); };
    v.kept = (await ask('mode places')).dropped; v.strokes = 0; for (; v.strokes < 20 && stream.words.at(-1).movement; v.strokes++) await stroke(v.strokes % 2 ? 7 : -7, v.strokes % 2 ? 3 : -3); await word('places again', 3000, w => !w.movement); v.after = await places(20, 40);
    return good(v, v.toldMs < 1200, stood.x === W / 2, stood.y === H / 2, v.strokes <= 6, v.after.exact === 20);
  });
  // The viewer goes away with the button down: the desktop lets go of it, and the lock goes on after the viewer has said so again.
  await step('cut', async () => {
    await ask('moving on'); move(300, 300); button(true, [300, 300]); await sleep(150); await take(); await stream.cut(400); await sleep(300); const { events } = await take(); await ask('moving off'); const from = stream.words.length; stream.send({ type: 'pointer.hold', on: true }); await until('the word after the cut', 5000, () => stream.words.length > from && stream.words.at(-1).device === plugged);
    const v = { up: events.some(e => e.what === 'left up'), after: await places(20, 40) }; return good(v, v.up, v.after.exact === 20);
  });
  // The user ends the lock in the middle of a drag: it goes on, and the button comes up once, where the user lets go of it.
  await step('end in a drag', async () => {
    await sleep(100); await take(); move(400, 300); button(true, [400, 300]); await sleep(60); stream.send({ type: 'pointer.hold', on: false }); for (let n = 1; n <= 20; n++) { await sleep(8); move(400 + n * 15, 300 + n * 10); } button(false, [700, 500]); await sleep(200);
    const { events, own, mice } = await take(), clicks = events.filter(e => e.what !== 'wheel').map(e => [e.what, e.x, e.y]), by = plugged ? own : mice.injected; return good({ clicks, by }, JSON.stringify(clicks) === '[["left down",400,300],["left up",700,500]]', by?.down === 1, by.up === 1);
  });
  // Without the lock: places are injected as ever.
  await step('without', async () => { stream.send({ type: 'pointer.hold', on: false }); await sleep(300); const v = times.without = await places(100, 40), c = times.withoutClicks = await clicks(40, false); return good({ places: v, clicks: c }, v.exact === v.count, c.exact === c.count); });
  await step('second hold', async () => { const from = now(), was = stream.words.length; stream.send({ type: 'pointer.hold', on: true }); await until('the word', 5000, () => stream.words.length > was && stream.words.at(-1).device === plugged, 2); const v = { wordMs: Math.round(now() - from), ...await places(20, 40) }; return good(v, v.exact === v.count); });
  await step('end', async () => { button(true, [200, 200]); await sleep(100); await take(); const closed = await stream.stop(); await sleep(1500); const { events } = await take(); return good({ closed, up: events.some(e => e.what === 'left up') }, events.some(e => e.what === 'left up')); });
  // The lock as it was: movement, and the desktop's cursor in the picture. When does the pointer move, and when is the first picture with it here?
  if (await step('before: connect', async () => { await oneDisplay(); stream = await connect(1600, 900, { audio: false, pointer: 'lock' }); if (stream.answer.pointerHoldProtocol) throw Error('granted without being asked for'); await until('the same screen', 10_000, async () => (await ask('at')).width === W, 200); button(true, [W / 2, H / 2]); button(false, [W / 2, H / 2]); await sleep(300); stream.send({ type: 'cursor.compose', on: true }); await sleep(700); return stream.firstPictureMs; })) {
    await step('before: movement', async () => {
      await take(); const rows = [], shift = now() - performance.now(); let due = now() + 5; for (let n = 0; n < 120; n++) { await at(due); rows.push(now()); input({ event: 'moveRelative', dx: n % 2 ? 40 : -40, dy: n % 4 < 2 ? 24 : -24 }); due += 70; } await at(due);
      const { trace } = await take(), pictures = stream.times.map(t => t + shift), pointer = [], picture = [];
      for (const [n, from] of rows.entries()) { const end = rows[n + 1] ?? Infinity, moved = trace.find(t => t.at >= from && t.at < end); if (!moved) continue; pointer.push(moved.at - from); const seen = pictures.find(t => t >= moved.at && t < end); if (seen) picture.push(seen - from); }
      return good(times.before = { count: rows.length, pointerMs: middle(pointer), pictureMs: middle(picture), pictures: picture.length }, picture.length > 60);
    });
    await step('before: end', () => stream.stop());
  }
}
await ask('mode places').catch(() => {}); line.write('quit\n'); await step('signOut', signOut);
console.log('times ' + JSON.stringify(times)); process.exit(steps.every(s => s.ok) ? 0 : 1);
