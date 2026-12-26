// Hours of one person's use against the real Host: sizes, clicks, a viewer and a Host that lose their connections, ends
// and new connections, in an order drawn from a seed. Every action must give pictures again in its time; a stream that
// ends by itself, a picture that stands still and a process that keeps growing (samples.csv of run.ps1) are faults.
// With names of actions ("again", "size,drag") only these are drawn: many more of a thing that goes wrong rarely.
// "count", "soon", "twice", "two", "welcome" and "states" are drawn only when they are named, "laid" also by itself from Host 1.1.108 on. "first" beside the names ends
// the run at its first failure: the Host keeps its last rows only, and these are then the ones of that failure.
//   node soak.mjs <origin> <control> <out folder> <minutes> [seed] [names]
import { appendFileSync, existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { execFile, execFileSync } from 'node:child_process';
import { promisify } from 'node:util';
import { act, connect, connectBoth, desktop, displays, keepsLayout, layout, now, oneDisplay, out, signIn, signOut, sleep, state, twoDisplays, until } from './viewer.mjs';

const minutes = Number(process.argv[5]), seed = Number(process.argv[6] ?? 1); if (!(minutes > 0)) throw Error('how many minutes?');
let random = seed >>> 0; const roll = n => { random = (Math.imul(random, 1664525) + 1013904223) >>> 0; return Math.floor(random / 2 ** 32 * n); };
const sizes = [[1600, 900], [1280, 800], [1920, 1080], [1366, 768], [1080, 1920], [2560, 1440], [1024, 768], [1920, 1200], [800, 600], [2160, 1350]];
const began = now(), end = began + minutes * 60_000, rows = []; let stream, files = 0, countAt = -1e9, asked = 0, last = false;
const note = row => { rows.push(row); appendFileSync(join(out, 'soak.jsonl'), JSON.stringify(row) + '\n'); if (!row.ok) console.log('FAIL', JSON.stringify(row)); };
const even = v => v - v % 2;

const actions = {
  // A stretch of plain watching. The test picture changes all the time, so a second without one is a stall.
  watch: [5, async () => { const ms = 20_000 + roll(40_000); await sleep(ms); stream.live(); const rate = stream.rate(ms - 500); if (rate.longestGapMs > 1000 || rate.fps < 10) throw Error(JSON.stringify(rate)); return rate; }],
  click: [4, async () => { await stream.click(); }],
  size: [4, async () => { const [w, h] = sizes[roll(sizes.length)].map(even); if (stream.info.sourceWidth === w && stream.info.sourceHeight === h) return 'same'; const keep = rows.length % 10 === 0 && files < 40 ? `soak${++files}` : undefined; return { w, h, ...await stream.size(w, h, keep) }; }],
  // Somebody drags the window's edge: several sizes before the first one is done.
  drag: [1, async () => { for (let n = 0; n < 6; n++) { stream.send({ type: 'stream.resize', requestId: `drag-${n}-${Math.round(now())}`, monitor: '0', width: 1000 + n * 64, height: 700 + n * 36, fps: 60 }); await sleep(90); } return { ...await stream.size(1440, 900) }; }],
  cut: [3, async () => ({ ms: await stream.cut() })],
  // Windows lays its displays out anew by itself (from Host 1.1.108 on); one time in three a new size comes at that moment, one time in three the end.
  laid: [keepsLayout() ? 1 : 0, async () => {
    const how = ['extend', 'internal', 'external', 'clone'][roll(4)], then = roll(3), waitMs = roll(8) * 100, [w, h] = sizes[roll(sizes.length)].map(even);
    if (then === 0) return { how, ...await stream.laidOut(how) };
    if (then === 1) { let sized; await layout(how, row => { if (row.event === 'set') sized = sleep(waitMs).then(() => stream.size(w, h)).then(value => ({ value }), error => ({ error })); }, 6000); const { value, error } = await sized; if (error) throw Error(`${how}, ${w}x${h} ${waitMs} ms after it: ${error.message}`); await stream.click(); return { how, waitMs, w, h, ...value }; }
    try { const value = await stream.endLaidOut(how, waitMs, own); stream = await start(); return { how, waitMs, ...value, firstPictureMs: stream.firstPictureMs }; } catch (error) { throw Error(`${how}, the end ${waitMs} ms after it: ${error.message}`); }
  }],
  cutTwice: [1, async () => { await stream.cut(); return { ms: await stream.cut() }; }],
  away: [1, async () => ({ ms: await stream.cut(3000 + roll(9000)) })],
  cutHost: [2, async () => ({ ms: await stream.cutHost() })],
  restart: [1, async () => { const { dials, pictureMs } = await stream.restart(1000 + roll(4000)); return { ms: pictureMs, dials }; }],
  again: [3, async () => { await stream.stop(); const { sessions } = await until('the session to be gone', 10_000, async () => { const s = await state(); return s.sessions.length === 0 && s; }).then(v => v.value); await sleep(roll(8000)); stream = await start(); return { firstPictureMs: stream.firstPictureMs, sessions: sessions.length }; }],
  // The count of virtual monitors with nobody connected: two, then one again (somebody who used two windows and comes
  // back with one). The desktop is at rest both times, its own screens on; the new connection after it must show pictures.
  // The server takes ten such requests a minute from one account and this makes two: one every 13 s at most.
  count: [0, async () => { await stream.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0); await sleep(Math.max(0, countAt + 13_000 - now())); countAt = now(); const two = await twoDisplays(), one = await oneDisplay(); stream = await start(); return { twoMs: two.ms, ms: one.ms, firstPictureMs: stream.firstPictureMs }; }],
  // The same, and the connection comes some moments after the count: the Host looks at its new screen by itself then, with a program of
  // its own at the desktop. A connection that meets it must wait for it, not be refused.
  soon: [0, async () => {
    await stream.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0); await sleep(Math.max(0, countAt + 13_000 - now())); countAt = now();
    // The two rest long enough for the Host to have looked at them: only then its look after the change begins at one monitor.
    await twoDisplays(); await sleep(11_000); await oneDisplay(); countAt = now(); const waitMs = roll(30) * 100, [w, h] = sizes[roll(sizes.length)].map(even); await sleep(waitMs);
    try { stream = await connect(w, h, { audio: false }); await stream.pictures(20, 15_000); } catch (error) { throw Error(`${waitMs} ms after the count: ${error.message}`); } return { waitMs, firstPictureMs: stream.firstPictureMs };
  }],
  // Eight changes of the count, each up to seven seconds after the one before (by several administrators: the server takes ten a minute
  // from one). The Host looks at its new screens by itself in those seconds; a change that meets that look must wait for it. Once
  // (12-26) it was refused, and the desktop then took nobody for more than half a minute. It is asked at once, as the app
  // does, without looking first whether the desktop is ready. "Not ready yet" is asked again: that is no fault.
  twice: [0, async () => {
    await stream.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0); const took = [];
    for (let n = 0; n < 8; n++) {
      const waitMs = n ? roll(70) * 100 : 0, count = n % 2 ? 1 : 2; await sleep(waitMs); let answer, notYet = 0;
      for (const at = now(); ; notYet++) { answer = await (await act(`monitors?n=${count}&by=${1 + asked++ % 6}`)).json(); if (answer.ok || answer.error || now() - at > 30_000) break; await sleep(200); }
      if (!answer.ok) {
        const at = now(); while (now() - at < 90_000 && !(await (await act(`monitors?n=${count}&by=${1 + asked++ % 6}`)).json()).ok) await sleep(1500);
        throw Error(`change ${n + 1} to ${count}, ${waitMs} ms after the one before: ${JSON.stringify(answer)}; the desktop took it again after ${Math.round(now() - at)} ms`);
      }
      took.push([waitMs, answer.afterMs, notYet]);
    }
    stream = await start(); return { took, firstPictureMs: stream.firstPictureMs };
  }],
  // Two monitors in one connection. The Host's connections are cut, and as soon as the pictures are back both monitors get new sizes,
  // four times. Once (12-26, GitHub 51943746140) the size 25 ms after such a return ended the connection with capture_failed. The first
  // failure ends the run: the Host keeps its last rows only.
  two: [0, async () => {
    await stream.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0); await sleep(Math.max(0, countAt + 13_000 - now())); countAt = now();
    await twoDisplays(); const both = await connectBoth([[1600, 900], [1280, 800]]), rounds = [];
    try {
      for (let n = 0; n < 4; n++) {
        const was = both.resumed ?? 0, from = now(), keys = both.both(40_000); await act('cut-host'); await act('cut-tracks');
        await until('session.resumed', 40_000, () => both.live() && (both.resumed ?? 0) > was); await keys; const back = Math.round(now() - from), waitMs = roll(4) * 50; await sleep(waitMs);
        const { infoMs } = await both.sizes(n % 2 ? [[1600, 900], [1280, 800]] : [[1280, 800], [1600, 900]]); rounds.push([back, waitMs, Math.round(infoMs)]); await sleep(1000 + roll(3000)); both.live();
      }
    } catch (error) { last = true; throw Error(`round ${rounds.length + 1}: ${error.message}; ${JSON.stringify(both.messages.slice(-8))}`); }
    await both.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0); stream = await start(); return { rounds, firstPictureMs: both.firstPictureMs };
  }],
  // The Host's service starts while the welcome screen shows, as it does after Windows has started (welcome.ps1), and the person's
  // desktop shows half a second to four and a half seconds later: how long after that the server hears of a desktop that can be used.
  welcome: [0, async () => {
    await stream.stop(); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0);
    const waitMs = 500 + roll(40) * 100, seen = []; let last = null, done = false;
    const watching = (async () => { while (!done) { const { host } = await state(), usable = !!(host?.connected && host.capabilities?.streaming), at = Date.now(); if (usable !== last) { last = usable; seen.push([usable, at]); } await sleep(20); } })();
    try {
      const { running, back } = JSON.parse((await promisify(execFile)('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(import.meta.dirname, 'welcome.ps1'), String(waitMs)], { encoding: 'utf8', timeout: 60_000 })).stdout.trim().split(/\r?\n/).at(-1));
      const usable = () => seen.find(([value, at]) => value && at > running); await until('a desktop that can be used', 30_000, async () => usable(), 20);
      const early = usable()[1] < back; stream = await start(); return { ms: usable()[1] - back, waitMs, early, afterStartMs: usable()[1] - running, firstPictureMs: stream.firstPictureMs };
    } finally { done = true; await watching; }
  }],
  // What the list says of the desktop in the four seconds after its stream is ended, read every 25 ms. The apps decide
  // from it whether the next connection may start: one asked for within a second (a setting changed in the window)
  // must wait for the desktop, not be told that it cannot do this. Every change is kept with its time.
  states: [0, async () => {
    const began = now(), seen = []; let last = ''; stream.send({ type: 'session.stop' });
    while (now() - began < 4000) {
      const d = await desktop(), c = d.host?.capabilities ?? {};
      const key = JSON.stringify([d.sessionCleanup?.pending === true ? d.sessionCleanup.phase ?? 'pending' : '', d.host?.connected === true, d.connectionModes?.stream ?? d.canConnect, c.streaming === true, c.virtualMonitorControl === true, c.virtualDisplayReady === true, c.interactiveSession === true, c.viewportFailureReason ?? '', c.monitors?.length ?? -1, d.display?.supported === true, d.display?.activeCount ?? -1, d.display?.stale === true, d.display?.busy === true]);
      if (key !== last) { last = key; seen.push([Math.round(now() - began), ...JSON.parse(key)]); }
      await sleep(25);
    }
    await until('the end', 8000, () => stream.closed); await until('the session to be gone', 10_000, async () => (await state()).sessions.length === 0);
    stream = await start(); return { fields: 'ms cleanup online canStream streaming control displayReady interactive reason monitors supported count stale busy', states: seen, firstPictureMs: stream.firstPictureMs };
  }],
};
const named = (process.argv[7] ?? '').split(',').filter(Boolean), only = named.filter(name => name !== 'first'), first = named.length > only.length; for (const name of only) if (!actions[name]) throw Error(`no action ${name}`);
const draw = Object.entries(actions).flatMap(([name, [weight]]) => Array(only.includes(name) ? weight || 1 : only.length ? 0 : weight).fill(name));
async function start() {
  const [w, h] = sizes[roll(sizes.length)].map(even);
  // The display count goes back to the person's own after an end; the apps look each time.
  await oneDisplay(); const slow = setTimeout(stacks, 3000);
  try { const s = await connect(w, h, { audio: roll(2) === 0 }); await s.pictures(20, 15_000); return s; } finally { clearTimeout(slow); }
}
// A start without a picture after three seconds: what every thread of the Host, the display driver's process and the
// window manager is doing at that moment (slow-*.dmp; read into slow-*.txt after the run). Six times at most.
// A process named in `missed` did not answer within five seconds; the debugger ended then may have left it halted, so what
// fails after that row is the tool's doing.
const cdb = 'C:\\Program Files (x86)\\Windows Kits\\10\\Debuggers\\x64\\cdb.exe'; let slow = 0; const dumps = [];
function stacks() {
  if (!existsSync(cdb) || ++slow > 6) return; const at = new Date().toISOString(), missed = [];
  try {
    const list = execFileSync('tasklist.exe', ['/fo', 'csv', '/nh'], { encoding: 'utf8' }).split(/\r?\n/).map(l => l.split('","').map(v => v.replaceAll('"', ''))).filter(v => /^(MultitapHost.*|dwm|WUDFHost|csrss)\.exe$/i.test(v[0]));
    for (const [name, pid] of list) { const file = join(out, `slow-${slow}-${name}-${pid}.dmp`); try { execFileSync(cdb, ['-pv', '-p', pid, '-c', `.dump /m ${file};q`], { stdio: 'ignore', timeout: 5000 }); if (existsSync(file)) dumps.push(file); } catch { missed.push(name); } }
  } catch { }
  appendFileSync(join(out, 'slow.jsonl'), JSON.stringify({ at, slow, missed, tookMs: Date.now() - Date.parse(at) }) + '\n');
}

console.log(`soak: ${minutes} minutes, seed ${seed}${only.length ? `, only ${only}` : ''}`); await signIn(); await oneDisplay(); const own = keepsLayout() ? await displays() : null; stream = await start();
let nextLine = now() + 600_000, nextInput = now() + 600_000;
while (now() < end) {
  const name = draw[roll(draw.length)], at = now(), row = { at: new Date().toISOString(), name, ok: true };
  try { row.value = await actions[name][1](); } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 1200); row.closed = stream.closed; row.messages = stream.messages.slice(-8); }
  row.ms = Math.round(now() - at); note(row); if (last || first && !row.ok) break;
  if (!row.ok) { // Not tried again: the next action starts from a new connection.
    try { stream.ws?.terminate(); await sleep(2000); await until('the session to be gone', 60_000, async () => (await state()).sessions.length === 0, 500).catch(() => act('cut')); stream = await start(); }
    // Only what follows a new connection counts: three times without one ends the run.
    catch (error) {
      note({ at: new Date().toISOString(), name: 'recover', ok: false, error: String(error.message ?? error).slice(0, 500) }); let again = 0;
      while (++again < 3) { await sleep(30_000); try { stream = await start(); break; } catch (next) { note({ at: new Date().toISOString(), name: 'recover', ok: false, error: String(next.message ?? next).slice(0, 500) }); } }
      if (again >= 3) break;
    }
  }
  // The server signs out somebody who touches nothing for half an hour; the actions drawn may have no input in them.
  if (now() > nextInput) { nextInput += 600_000; try { await stream.click(); } catch (error) { note({ at: new Date().toISOString(), name: 'input', ok: false, error: String(error.message ?? error).slice(0, 500) }); } }
  if (now() > nextLine) { nextLine += 600_000; console.log(`${Math.round((now() - began) / 60_000)} min: ${rows.length} actions, ${rows.filter(r => !r.ok).length} failed`); }
}
try { await stream.stop(); await signOut(); } catch { }
for (const file of dumps) try { writeFileSync(file.replace(/dmp$/, 'txt'), execFileSync(cdb, ['-z', file, '-y', 'srv*C:\\sym*https://msdl.microsoft.com/download/symbols', '-c', '~*kn 40;q'], { encoding: 'utf8', timeout: 180_000, maxBuffer: 64 << 20 })); } catch { }

// What each action took, and whether a process of the Host grew: its last quarter against its second one.
const by = {}; for (const r of rows) { const b = by[r.name] ??= { times: 0, failed: 0, ms: [] }; b.times++; if (!r.ok) b.failed++; const v = r.value?.ms ?? r.value?.pictureMs ?? r.value?.firstPictureMs; if (v !== undefined) b.ms.push(v); }
for (const b of Object.values(by)) { b.ms.sort((x, y) => x - y); const at = q => b.ms[Math.min(b.ms.length - 1, Math.floor(q * b.ms.length))]; b.ms = b.ms.length ? { half: at(.5), p95: at(.95), most: b.ms.at(-1) } : undefined; }
const report = { minutes: Math.round((now() - began) / 60_000), seed, actions: rows.length, failed: rows.filter(r => !r.ok).length, by, growth: {}, grew: [] };
const samples = existsSync(join(out, 'samples.csv')) ? readFileSync(join(out, 'samples.csv'), 'utf8').replace(/^\uFEFF/, '').trim().split(/\r?\n/).slice(1).map(l => l.split(',')) : [];
// Windows' own window manager keeps about ten handles for every change of the display and the process of the display
// driver (a signed driver that is taken as it is) about one, both with memory that stays flat.
const changes = [by.size, by.drag, by.again].reduce((sum, b) => sum + (b?.times ?? 0), 0) + 3 * (by.count?.times ?? 0);
const quarter = (list, n) => { const from = Math.floor(list.length * (n - 1) / 4), part = list.slice(from, Math.floor(list.length * n / 4)).sort((a, b) => a - b); return part[part.length >> 1]; };
for (const what of new Set(samples.map(s => s[1]))) for (const [column, name, ratio, least] of [[2, 'privateMB', 1.25, 25], [3, 'handles', 1.2, 150], [4, 'threads', 1.3, 10], [5, 'gdi', 1.3, 100], [6, 'user', 1.3, 100]]) {
  const list = samples.filter(s => s[1] === what).map(s => Number(s[column])); if (list.length < 40) continue;
  const early = quarter(list, 2), late = quarter(list, 4); (report.growth[what] ??= {})[name] = [early, late]; if (late > early * ratio && late - early > least + (name === 'handles' ? ({ dwm: 25, WUDFHost: 3 }[what] ?? 0) * changes : 0)) report.grew.push(`${what} ${name} ${early} -> ${late}`);
}
writeFileSync(join(out, 'soak.json'), JSON.stringify(report, null, 1)); console.log(JSON.stringify(report, null, 1));
process.exit(report.failed || report.grew.length ? 1 : 0);
