// The Host while the size of the picture changes again and again, with sound playing: does its worker live through it? A real PC lost it once, right after a
// new size was set and before the first word of the new stream (0xC0000005), 50 s after the virtual speaker had come.
//   node sizes.mjs <origin> <control> <out folder> <minutes> <seed> <ways, with commas> [slow]
// ways, in turn until the time is over:
//   single  sizes 1 to 3 s apart, each until pictures of it come
//   drag    6 to 14 sizes, each asked for as soon as the one before it is there, as an edge of the window that is pulled (the server lets two a second through)
//   device  a second sound device comes or goes within 0.7 s of a new size, and two more sizes at once (SOUND_CARD: the instance id of the machine's own card);
//           while it is there Windows is also told to play to it, or to the speaker again, within 0.7 s of a size
//   rounds  connect, sizes in the first second while the speaker comes, and disconnect, also in the middle of a size
// In a third of the rounds nothing plays.
// Each size is a line: whether its epoch came, and after how long; each process of the Host that ends, with its code. A death is told at once with Windows'
// own words (event 1000: module and offset), the Host's last rows and the dump, and the run goes on. slow: three times as patient (full page heap).
// SIZES_APP: the viewer is as the apps are, with the media over UDP, lossless tiles and the automatic rate (udp-view.mjs).
// SOUND_EXE is sound.cs, ENDS_EXE ends.cs, DUMPS the folder of Windows' dumps, QA_BASE where a dump is sent at once.
import { execFile, spawn } from 'node:child_process';
import { constants, setPriority } from 'node:os';
import { existsSync, readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, now, oneDisplay, out, signIn, sleep, state, until } from './viewer.mjs';

setPriority(constants.priority.PRIORITY_ABOVE_NORMAL); // the viewer is another machine in real life
const minutes = Number(process.argv[5]), seed = Number(process.argv[6]), ways = process.argv[7].split(','), slow = process.argv[8] === 'slow' ? 3 : 1, { SOUND_EXE: exe, ENDS_EXE: watcher, DUMPS: dumps, SOUND_CARD: card, QA_BASE: base } = process.env;
if (!(minutes > 0) || !existsSync(exe) || !existsSync(watcher) || !existsSync(dumps)) throw Error('minutes, SOUND_EXE, ENDS_EXE or DUMPS');
let r = seed * 2654435761 >>> 0; const random = () => { r = r + 0x6D2B79F5 >>> 0; let t = r; t = Math.imul(t ^ t >>> 15, t | 1); t ^= t + Math.imul(t ^ t >>> 7, t | 61); return ((t ^ t >>> 14) >>> 0) / 4294967296; }, among = (a, b) => a + Math.floor(random() * (b - a + 1)), pick = list => list[among(0, list.length - 1)];
const file = name => join(out, name), lines = name => existsSync(file(name)) ? readFileSync(file(name), 'utf8').split('\n').filter(Boolean).flatMap(l => { try { return [JSON.parse(l)]; } catch { return []; } }) : [];
const run = (program, args, limit = 60_000) => new Promise(done => execFile(program, args, { windowsHide: true, maxBuffer: 1 << 26, timeout: limit }, (error, text, errors) => done(text || errors || String(error?.message ?? ''))));
const clock = (at = Date.now()) => new Date(at).toISOString().slice(11, 23), say = text => console.log(`${clock()} ${text}`);
const hostLog = () => ['events.previous.jsonl', 'events.jsonl'].map(name => join(process.env.ProgramData ?? '', 'Multitap', 'Host', name)).filter(existsSync).flatMap(path => { try { return readFileSync(path, 'utf8').split('\n').filter(l => l.includes('"hostAction"')).flatMap(l => { try { return [JSON.parse(l)]; } catch { return []; } }); } catch { return []; } });
const sizes = [[1280, 720], [1600, 900], [1920, 1080], [1366, 768], [1024, 768], [1440, 900], [1720, 1000], [1100, 640]], any = () => random() < 0.5 ? pick(sizes) : [among(400, 960) * 2, among(300, 540) * 2];
const count = { sizes: 0, came: 0, refused: 0, missing: 0, connects: 0, faults: 0, ends: 0, deaths: 0 }, by = {}, deaths = []; let stream = null, way = '', told = 0, seenDumps = 0, tone = null;
const isDeath = code => /^0x[89CE]/.test(code) && code !== '0xC000013A', ours = () => readdirSync(dumps).filter(name => /^MultitapHost.*\.dmp$/i.test(name));
// What Windows plays to at this moment: the speaker, the card, or nothing.
const device = () => { const last = lines('sound-devices.jsonl').filter(v => v.event === 'isDefault' || v.event === 'watching').at(-1); return !last?.name ? 'none' : /Multitap/.test(last.name) ? 'speaker' : 'card'; };
const held = () => ours().length > seenDumps; // Windows writes the dump while the process still stands

// What ended since the last look. A code of Windows' own (0xC...) is a death.
async function look() {
  const rows = lines('ends.jsonl'), fresh = rows.slice(told), ended = fresh.filter(v => v.event === 'end'); told = rows.length; let died = false; for (const v of fresh) if (v.event === 'checked' && (slow > 1 || v.heap !== 'no')) say(`  process ${v.pid}: heap checked: ${v.heap}`);
  for (const v of ended) { const began = rows.findLast(s => s.event === 'start' && s.pid === v.pid && s.at <= v.at), death = isDeath(v.code); count.ends++;
    say(`  process ${v.pid} (session ${began?.session}, ${String(began?.command ?? '').replace(/^"[^"]*"\s*/, '').slice(0, 60)}) ended with ${v.code} after ${(v.livedMs / 1000).toFixed(1)} s${death ? '  <== DIED' : ''}`); if (death) { died = true; count.deaths++; await dead(v); } }
  return died;
}
async function dead(v) {
  const row = { at: new Date(v.at).toISOString(), pid: v.pid, code: v.code, livedMs: v.livedMs, way, after: count.sizes, device: device() }; await sleep(3000);
  const words = await run('wevtutil.exe', ['qe', 'Application', '/q:*[System[(EventID=1000 or EventID=1001) and TimeCreated[timediff(@SystemTime) <= 300000]]]', '/f:text', '/rd:true', '/c:4']), fault = /Faulting module name:\s*([^,\r\n]+)[\s\S]*?Exception code:\s*(\S+)[\s\S]*?Fault offset:\s*(\S+)/.exec(words); row.words = words; row.fault = fault?.slice(1, 4);
  say(`  FAULT ${fault ? `${fault[1]} +${fault[3]} (${fault[2]})` : 'not in the event log'}`); say('  ' + words.split(/\r?\n/).filter(l => /Fault|Exception|Report Id|Description/i.test(l)).slice(0, 12).join(' | '));
  const rows = hostLog().filter(h => Date.parse(h.time) > v.at - 90_000 && Date.parse(h.time) <= v.at + 500); row.rows = rows.slice(-60); say('  the last rows of the Host: ' + rows.slice(-26).map(h => `${h.time.slice(17, 23)} ${h.values.action}/${h.values.stage ?? ''}${h.values.error ? ' e' + h.values.error : ''}`).join(', '));
  const all = ours(), mine = all.find(name => name.includes('.' + v.pid + '.')) ?? all.at(-1); seenDumps = all.length; row.dump = mine;
  if (!mine) say('  no dump'); else { say(`  dump ${mine} ${(statSync(join(dumps, mine)).size / 1048576).toFixed(0)} MB`);
    if (base && deaths.length < 3) { const zip = join(dumps, mine + '.zip'); await run(watcher, ['zip', join(dumps, mine), zip], 300_000); if (existsSync(zip)) say(`  sent ${(statSync(zip).size / 1048576).toFixed(0)} MB: ${(await run('curl.exe', ['-sS', '-T', zip, '-w', '%{http_code}', `${base}/dump-${process.env.QA_JOB ?? 'job'}-${deaths.length + 1}.zip`], 600_000)).trim()}`); } }
  deaths.push(row); save();
}
const save = () => writeFileSync(file('sizes.json'), JSON.stringify({ seed, ways, minutes, slow, count, by, deaths }, null, 1));

const back = () => until('the Host at the server', 120_000 * slow, async () => { const { host } = await state(); return host?.connected && host.capabilities?.streaming; }, 200);
async function open() {
  await back(); for (let n = 0; ; n++) try { await oneDisplay(); break; } catch (error) { if (n >= 2) throw error; say(`  one display: ${String(error.message).slice(0, 200)}`); }
  const [w, h] = pick(sizes); stream = await connect(w, h, { opus: true, pointer: 'hold', lock: true, app: !!process.env.SIZES_APP }); count.connects++; say(`connected ${w}x${h}, first picture after ${stream.firstPictureMs} ms, Windows plays to: ${device()}`);
}
const path = () => stream?.app ? say(`  over UDP: ${JSON.stringify(stream.app.counts)}`) : undefined;
async function close(wait = true) { if (!stream) return; path(); const s = stream; stream = null; if (s.closed) return; try { s.send({ type: 'session.stop' }); if (wait) await until('the end', 8000 * slow, () => s.closed); } catch (error) { say(`  the end: ${String(error.message).slice(0, 200)}`); } }

// One new size. quick: over when the Host says it is there; otherwise when pictures of it, and sound, have come. drop: nobody waits for it.
async function size(w, h, { quick = false, drop = false } = {}) {
  const n = ++count.sizes, b = by[way] ??= { sizes: 0, came: 0 }, was = stream.info, old = was.epoch ?? 0, sound = stream.sound, began = now(); let id = '', refused = 0, again = null, why = null; b.sizes++;
  const ask = () => { again = null; id = `size-${n}-${refused}`; stream.send({ type: 'stream.resize', requestId: id, monitor: '0', width: w, height: h, fps: 60 }); }, line = text => say(`#${n} ${way} ${w}x${h} ${text} (${device()})`), dying = () => { if (held()) throw Error('a process of the Host is dying'); return stream.live(); };
  try {
    ask(); if (drop) { await sleep(among(0, 600)); line('left in the middle of it'); return true; }
    const { ms } = await until('the new size', 30_000 * slow, () => {
      if (stream.refused?.requestId === id) { const { reason, unchanged } = stream.refused; stream.refused = null; why = reason; refused++; if (!unchanged || !['resize_in_progress', 'resize_rate_limited'].includes(reason)) throw Error(`refused: ${reason}`); again = now() + 80; }
      if (again !== null && now() > again) ask(); return dying() && stream.info !== was && (stream.info.epoch ?? 0) !== old; }, 10);
    const { epoch, sourceWidth, sourceHeight } = stream.info; let text = `epoch ${old} -> ${epoch} after ${ms} ms${refused ? `, asked again ${refused} times` : ''}${sourceWidth === w && sourceHeight === h ? '' : ` but ${sourceWidth}x${sourceHeight}`}`;
    if (!quick) { const first = await until('a picture of the new size', 20_000 * slow, () => dying() && stream.epoch === epoch, 10), heard = stream.sound; text += `, picture ${ms + first.ms} ms, ` + (!tone ? 'nothing plays' : device() === 'none' ? 'no sound device' : await until('sound', 4000 * slow, () => dying() && stream.sound > heard, 10).then(v => `sound ${ms + first.ms + v.ms} ms`, () => 'NO SOUND')); }
    count.came++; b.came++; line(text); return true;
  } catch (error) { const text = String(error.message).slice(0, 200); if (text.startsWith('refused')) { count.refused++; line(text); return true; } count.missing++; line(`NO NEW EPOCH: ${text} after ${Math.round(now() - began)} ms${why ? ', last refusal ' + why : ''}, ${stream.sound - sound} packets of sound since`); return false; }
}
const works = {
  async single() { for (let n = 0; n < 8; n++) { if (!await size(...any())) return; await look(); await sleep(among(1000, 3000)); } },
  async drag() { let w = among(450, 900) * 2, h = among(320, 520) * 2; const dw = (among(4, 30) * 2) * pick([1, -1]), dh = among(-16, 16) * 2; for (let n = among(6, 14); n > 0; n--) { w = Math.min(1920, Math.max(800, w + dw)); h = Math.min(1080, Math.max(600, h + dh)); if (!await size(w, h, { quick: n > 1 })) return; } await sleep(among(100, 1500)); },
  async device() {
    if (!card) throw Error('no SOUND_CARD'); let on = false; const turn = async v => { on = v; const text = await run(exe, ['card', card, v ? '1' : '0']); if (!/"answer":0\b/.test(text)) say(`  card ${v ? 'on' : 'off'}: ${text.trim().slice(0, 200)}`); };
    const choose = async () => { let list = []; try { list = JSON.parse(await run(exe, ['list'])).outputs.filter(d => d.state === 'active'); } catch (error) { say(`  the devices: ${error.message}`); } const to = list.find(d => /Multitap/.test(d.name) === (device() !== 'speaker')); if (!to) { say(`  nothing else to play to (${list.length})`); return; } const text = await run(exe, ['choose', to.id]); if (!/0x00000000/.test(text)) say(`  choosing ${to.name}: ${text.trim().slice(0, 200)}`); };
    for (let n = 0; n < 9; n++) { const early = among(-700, 700), turning = sleep(Math.max(0, early)).then(() => on && random() < 0.6 ? choose() : turn(!on)); await sleep(Math.max(0, -early)); let good = await size(...any(), { quick: random() < 0.5 }); await turning; for (let k = 0; good && k < 2; k++) { good = await size(...any(), { quick: true }); await sleep(among(0, 500)); } if (!good) { if (on) await turn(false); return; } await look(); await sleep(among(300, 3500)); }
    if (on) await turn(false); },
  async rounds() { for (let n = 0; n < 4; n++) { await close(random() < 0.7); await sleep(among(0, 4000)); await look(); await open(); let good = true; for (let k = among(1, 4); good && k > 0; k--) { await sleep(among(0, 400)); good = await size(...any(), { quick: random() < 0.7 }); } if (!good) return; if (random() < 0.35) await size(...any(), { drop: true }); else await sleep(among(0, 1500)); } }
};

const over = Date.now() + minutes * 60_000, stop = file('watch-end'), quiet = { stdio: 'ignore', windowsHide: true }, screen = [spawn(exe, ['watch', file('sound-devices.jsonl'), stop], quiet), spawn(watcher, ['watch', file('ends.jsonl'), stop, 'MultitapHost'], quiet), spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(import.meta.dirname, 'screen.ps1'), '-Out', out], quiet)].at(-1);
let plays = 0, fault = null, bad = 0; const play = () => { tone = spawn(exe, ['tone', file(`tone-${++plays}.jsonl`), '7200', '7300'], quiet); const mine = tone; tone.on('exit', code => { if (Date.now() < over && tone === mine) { say(`  the program that plays ended with ${code}`); setTimeout(() => { if (tone === mine) play(); }, 1000); } }); }; play();
try {
  await signIn(); way = 'start'; await open(); say(`the speaker: ${await until('the speaker', 30_000 * slow, () => device() === 'speaker', 100).then(v => `${v.ms} ms after the first picture`, () => `NOT THERE, Windows plays to: ${device()}`)}`); await sleep(3000); path();
  for (let n = 0; Date.now() < over; n++) {
    way = ways[n % ways.length];
    try { if (!stream || stream.closed) { if (stream?.closed) say(`the stream had ended: ${JSON.stringify(stream.closed)}`); await open(); } const silent = random() < 0.33; if (silent && tone) { const was = tone; tone = null; was.kill(); say('  nothing plays'); } else if (!silent && !tone) play(); await works[way](); bad = 0; }
    catch (error) { bad++; count.faults++; say(`FAULT of this round (${way}): ${String(error.message).slice(0, 400)}`); if (stream && !stream.closed) await close(); if (bad >= 6) throw Error('six rounds in a row did not work: ' + error.message); await sleep(3000); }
    if (held()) { say('a dump is being written'); await until('the end of the process', 300_000, () => lines('ends.jsonl').slice(told).some(v => v.event === 'end' && isDeath(v.code)), 500).catch(() => { say('  its process does not end'); seenDumps = ours().length; }); }
    if (await look() && deaths.length >= 4) { say('four deaths: enough'); break; } save();
  }
} catch (error) { fault = String(error.stack ?? error).slice(0, 1500); say('ENDED EARLY: ' + fault); }
await close().catch(() => {}); await sleep(3000); await look(); writeFileSync(stop, ''); await sleep(500); tone?.removeAllListeners('exit'); tone?.kill(); screen.kill(); save();
say(`RESULT seed ${seed} ${ways.join('+')}${slow > 1 ? ' page heap' : ''}: ${JSON.stringify({ ...count, by })}; ${deaths.length ? 'deaths: ' + deaths.map(d => `${d.code} ${d.fault ? d.fault[0] + ' +' + d.fault[2] : '?'} (${d.way}, after ${d.after} sizes, ${d.device})`).join('; ') : 'no process died'}`);
process.exit(deaths.length || fault ? 1 : 0);
