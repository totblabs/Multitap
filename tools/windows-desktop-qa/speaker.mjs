// The sound of a desktop without a sound device (virtual-speaker-v1), heard at the viewer's end: speaker.ps1 starts this beside a real Host and server.
//   node speaker.mjs <origin> <control> <out folder> <parts>
// parts, with commas: hear (a program that waits for a device, a tone of a minute, the second connection, PCM, a moving picture), off (the Windows Audio
// service does not run: nothing may be plugged in), life (connected and left 30 times, the service stopped, the worker and the service killed), idle (what
// the speaker costs while nothing plays), load (the tone at rest, for a minute beside a program that works as a game does, about 70 % of all processors, and for 20 s with every processor full, which is
// told and not judged; the limits are LIMITS below), goes (Windows has a device, and it goes away 1.7 s after the first picture, as on a PC whose only output is in
// its display cable), field (the two ways the records of a real PC show: no device from the stream's first moment on, and one that comes and goes about ten
// times within 0.1 s, is there for a second or two and is gone). SPEAKER_GOES says how: hidden (the output goes, its card stays: the nearest to a display cable), card (the card is switched
// off) or pulled (a USB headset of the virtual machine is pulled out, tools/win11-qa). Never on a machine somebody uses.
// first (the first plugging in on a Windows that never saw the speaker, and the connection after it), own (a minute with the machine's own device) and judge (every stretch of the tone that went to the speaker, over
// all parts of a job that share the file SPEAKER_BESIDE, with the machine's own device beside it).
// SPEAKER_HOST says which Host program this is, and stands in every line: released, candidate (the program that is to ship) or trial (one that takes the USB
// driver on a Windows Server too, which the shipping one does not). A pass of a trial is no pass of the program that ships.
// SOUND_EXE is sound.cs, compiled; FFMPEG decodes Opus. Each step is a row of speaker-<parts>.json; the sound of a step that failed is kept as .wav.
import { execFile, spawn, spawnSync } from 'node:child_process';
import { constants, cpus, uptime, setPriority } from 'node:os';
import { appendFileSync, existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, connectBoth, desktop, now, oneDisplay, out, signIn, signOut, sleep, state, twoDisplays, until } from './viewer.mjs';
import { change, compare, decode, faults, machines, measure, packet, stretches } from './sound.mjs';

setPriority(constants.priority.PRIORITY_ABOVE_NORMAL); // the viewer is another machine in real life; what it starts is of normal priority
let able = false; const which = process.env.SPEAKER_HOST || 'released', parts = (process.argv[5] ?? 'hear').split(','), exe = process.env.SOUND_EXE, steps = [], unix = at => performance.timeOrigin + at, here = at => at - performance.timeOrigin; let stream = null, n = 0;
// What is still good of the tone, decided 2027-01-01 before the program that ships was run: no hole over 20 ms, but where a clock of its own says that the machine stood still (machines() in sound.mjs). Two
// more cases are told and not counted: the change from one device to another has a limit of its own in each step, and in the first second of a stream a hole of up to 60 ms (START): a PC's own card had one of
// 31 ms there in 3 of 3 streams of Host 1.1.122, which has no speaker.
// (For an hour the rule was milder, "as many as the machine's own card has": those holes came from the pictures machine.mjs took of the virtual machine.)
// The very first plugging in on a Windows that never saw the speaker is a case of its own (`fresh`): it happens once per desktop, while Windows installs the device. Its first sound has 8 s, its holes are
// told, and the next connection is judged like every other.
// Under load, rest (20 s) and game (60 s), this much of what was played has to arrive as well; the
// machine is 55 to 92 % busy then, the stream's own work included, or the step shows nothing. full: told only. The controller's own receiving thread is an ordinary one and gets one turn in about 0.3 s while every
// processor is kept busy, on a Windows Server none, and nobody can raise it from outside. breaks (told): every hole of 2 ms or
// more and every jump of the tone. Its load begins one second after the tone: a program that is started under it comes 4 to 5 s late, and the load was over before the tone was.
// The sound card of a virtual machine has a clock of its own, 0.2 to 0.8 % too fast: it takes a minute's tone in 59.6 s, and so long it is heard at a local PC, whose sound is captured by the processor's clock
// (53095272925, 53104675222). The program measures it (devicePpm), and that much is not missing. The speaker's own clock is the processor's and gets no allowance.
const HOLE = 20, START = 60, FRESH = 8000, LIMITS = { rest: 0.995, game: 0.995, full: null }; let load = 'rest', fresh = false;
const file = name => join(out, name), lines = name => existsSync(file(name)) ? readFileSync(file(name), 'utf8').split('\n').filter(Boolean).map(l => JSON.parse(l)) : [];
const run = (program, ...args) => new Promise((done, fail) => execFile(program, args, { windowsHide: true, maxBuffer: 1 << 26 }, (error, text, errors) => error && error.code !== 0 ? fail(Error(`${args.slice(0, 2).join(' ')}: ${errors || text || error.message}`.slice(0, 500))) : done(text)));
let doing = ''; // what a step that stands still was waiting for
const powershell = text => run('powershell.exe', '-NoProfile', '-Command', `$ErrorActionPreference='Stop';${text}`), desk = async (...args) => { doing = `sound.exe ${args[0]}`; const v = JSON.parse(await run(exe, ...args)); doing = ''; return v; };
// What the Host and its speaker wrote down between two moments (milliseconds since 1970). 250: 39 plugged in, 40 not, 41 gone; a trial Host also writes 90 (Windows' sound paused and begins
// anew in the speaker: ms late), 91 (Windows opened it, 1, or closed it, 0), 92 (Windows' sound came so many ms late and was still played where it belongs), 93 (the speaker's own clock was late).
const beside = (from, to, zero = from) => hostLog().map(r => [Date.parse(r.time), r.values]).filter(([t, v]) => t >= from && t <= to && (v.action === 297 || v.action === 313 || (v.action === 250 && (v.stage >= 90 || (v.stage >= 39 && v.stage <= 41))))).map(([t, v]) => `${Math.round(t - zero)} ${v.action}/${v.stage}${v.stage === 91 ? ' setting ' + v.expected : v.error ? ' ' + v.error : ''}`);
// The Host's own rows of the sound: 297 what the capture did, 298 a physical PC's own speakers muted (then the capture is process loopback), 313 what became of the speaker. It tells the server now and then, so its own file is read.
const hostLog = () => ['events.previous.jsonl', 'events.jsonl'].map(name => join(process.env.ProgramData ?? '', 'Multitap', 'Host', name)).filter(existsSync).flatMap(path => readFileSync(path, 'utf8').split('\n').filter(l => l.includes('"hostAction"')).flatMap(l => { try { return [JSON.parse(l)]; } catch { return []; } }));
const rowsOf = async (...actions) => { const own = hostLog(); return (own.length ? own : (await state()).hostRows).filter(r => actions.includes(r.values?.action)); }, told = async () => (await rowsOf(297, 298, 313)).map(r => `${String(r.time).slice(11, 23)} ${JSON.stringify(r.values)}`);
const save = () => writeFileSync(file(`speaker-${parts.join('-')}.json`), JSON.stringify({ host: { which, version: process.env.HOST_VERSION }, steps, infos: stream?.infos, messages: stream?.messages, closed: stream?.closed, resumed: stream?.resumed }, null, 1));
const tones = new Set(); // programs that play: one whose step failed would be heard in the next one
// `most`: a step that stands still ends as a failure, and the next one begins.
async function step(name, work, most = 180) {
  const began = now(), row = { name, at: new Date().toISOString() }; steps.push(row);
  let clock; try { row.value = await Promise.race([work(row), new Promise((_, no) => { clock = setTimeout(() => no(Error(`it stood still: not over after ${most} s, at ${doing || 'nothing named'}`)), most * 1000); })]); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 1500); if (error.value) row.value = error.value; if (/^it stood still|^the stream ended/.test(row.error)) row.value = await who(); }
  clearTimeout(clock); for (const tone of tones) tone.kill(); row.ms = Math.round(now() - began); console.log(`${(now() / 1000).toFixed(1).padStart(6)} [${which} Host] ${row.ok ? 'PASS' : 'FAIL'} ${name} ${row.ok ? '' : row.error + ' '}${JSON.stringify(row.value ?? null).slice(0, 3000)}`); save(); return row.ok;
}
// Which side still answers: the server, the Host at it, Windows' sound.
async function who() { if (process.env.SPEAKER_HEADSET) await fetch('http://10.0.2.2:8000/press', { method: 'POST', body: '!picture' }).catch(() => 0); const within = async work => { const from = now(); return Promise.race([work().then(v => [Math.round(now() - from), v], error => String(error.message)), sleep(5000).then(() => 'no answer within 5 s')]); }; return { server: await within(async () => { const v = await state(); return [v.host?.connected, v.ends]; }), desktop: await within(async () => { const d = await desktop(); return { busy: d.display?.busy, cleanup: d.sessionCleanup?.pending, count: d.display?.activeCount }; }), sound: await within(async () => JSON.parse(await run(exe, 'list')).audio), host: await within(async () => JSON.parse(await run(exe, 'work', 'MultitapHost')).processes.map(p => `${p.session}:${p.threads}`)), stream: stream ? { closed: stream.closed, frames: stream.frames } : null, rows: hostLog().slice(-12).map(r => `${r.time.slice(11, 23)} ${r.values.action}/${r.values.stage ?? ''}`) }; }
const fail = (text, value) => { throw Object.assign(Error(text), { value }); };

// The speaker by what its USB says of itself; Windows' own name of the output goes with it.
const lasts = program => program.played * 1000 / (!program.device.some(isOurs_) && program.devicePpm > 0 ? 1 + Math.min(program.devicePpm, 20_000) / 1e6 : 1);
const isOurs_ = name => /Multitap/.test(name ?? ''), isOurs = node => /^USB\\VID_1209&PID_0003/i.test(node.id), ours = v => v.nodes.filter(isOurs), active = v => v.outputs.filter(o => o.state === 'active');
const shown = v => ({ service: v.audio, default: v.defaultName, outputs: v.outputs.map(o => `${o.name} ${o.state}`), speaker: ours(v).map(o => `${o.id} ${o.here ? 'here' : 'remembered'}${o.problem ? ' problem ' + o.problem : ''}`) });
// Every change of Windows' default, as sound.exe watch writes it down the whole time: [{ at (this clock), id, name }].
const defaults = (since = 0) => lines('sound-devices.jsonl').filter(r => r.event === 'isDefault' || r.event === 'watching').map(r => ({ at: here(r.at), id: r.event === 'watching' ? r.default : r.id, name: r.name })).filter(r => r.at >= since);
const changes = since => defaults(since).map(r => [Math.round(r.at - since), r.name]);
const gone = async (ms = 10_000) => { const from = now(), v = await until('the speaker to go', ms, async () => { const d = await desk('list'); return !ours(d).some(o => o.here) && !active(d).some(o => /Multitap/.test(o.name ?? '')) && d; }, 250); return { goneMs: v.ms, began: from, left: v.value }; };

// A program at the desktop plays `seconds` of the tone; `limit`, how long it waits for a device. Over when it is, with what it wrote down.
function play(name, seconds, { limit = 10, once = false } = {}) {
  const log = `tone-${++n}-${name}.jsonl`, began = now(), child = spawn(exe, ['tone', file(log), String(seconds), String(seconds + limit), ...(once ? ['once'] : [])], { stdio: 'ignore', windowsHide: true });
  tones.add(child); const over = new Promise(done => child.on('exit', code => { tones.delete(child); done(code); })), rows = () => lines(log), first = event => rows().find(r => r.event === event);
  return { name, began, rows, first, over, stop: () => child.kill(), async end() {
    // Without a device nothing is waited for that cannot come any more.
    const plays = until('the program to play', (limit + 3) * 1000, () => first('plays') || child.exitCode !== null, 50).then(() => true, () => false); if (!await plays) child.kill();
    const code = await Promise.race([over, sleep((seconds + limit + 10) * 1000).then(() => { child.kill(); return 'did not end'; })]); await sleep(600);
    const all = rows(), clocks = all.filter(r => r.event === 'clock' && r.played > 0), opens = all.filter(r => r.event === 'open'), last = clocks.at(-1);
    return { code, played: all.filter(r => ['closed', 'lost', 'moved'].includes(r.event)).reduce((sum, r) => sum + r.played, 0), playsAt: first('plays') ? here(first('plays').at) : null, endsAt: first('end') ? here(first('end').at) : null, uses: all.filter(r => ['plays', 'lost', 'moved', 'closed'].includes(r.event)).map(r => ({ at: here(r.at), event: r.event, name: opens.find(o => o.id === r.id)?.name })), device: opens.map(o => `${o.name} ${o.rate}/${o.channels}/${o.bits} at ${o.volume}${o.muted ? ' muted' : ''}`),
      heard: all.filter(r => !['clock', 'open', 'plays', 'start', 'state', 'added', 'removed', 'default'].includes(r.event)).map(r => `${Math.round(here(r.at) - began)} ${r.event}${r.error ? ' ' + r.error : ''}`), late: all.filter(r => r.event === 'late').length,
      ...(clocks.length > 5 && opens.length === 1 ? { devicePpm: Math.round(((last.played - clocks[1].played) / (last.counter - clocks[1].counter) - 1) * 1e6) } : {}) };
  } };
}
const wav = (name, packets) => { const body = Buffer.concat(packets.map(p => Buffer.from(p.pcm.buffer, p.pcm.byteOffset, p.pcm.byteLength))), head = Buffer.alloc(44); head.write('RIFF', 0); head.writeUInt32LE(36 + body.length, 4); head.write('WAVEfmt ', 8); head.writeUInt32LE(16, 16); head.writeUInt16LE(1, 20); head.writeUInt16LE(2, 22); head.writeUInt32LE(48_000, 24); head.writeUInt32LE(192_000, 28); head.writeUInt16LE(4, 32); head.writeUInt16LE(16, 34); head.write('data', 36); head.writeUInt32LE(body.length, 40); writeFileSync(file(name), Buffer.concat([head, body])); };
const format = () => (stream.layout ?? stream.info)?.audio;
// What the viewer heard of it. `hole`, `off`: what is still good (sound.mjs); null: told, not judged.
// `joined`: the connection came while the tone may have been playing already; what was played before is not missed.
// changed: [when a device went or came, for how long the sound may be away because of it].
async function hear(playing, { from = null, hole = HOLE, off = 100, joined = false, changed = null } = {}) {
  doing = 'the program that plays'; const program = await playing.end(); doing = 'the measuring'; stream.live(); const since = program.playsAt ?? playing.began, got = stream.heard.filter(([at]) => at >= (from ?? since) - 100).map(([at, data]) => packet(at, data));
  const pieces = decode(got, format()?.format === 'opus'), sound = measure(pieces, { from: from ?? since });
  // What the machine itself stood still for is not the Host's (machines() in sound.mjs).
  if (sound.toneAt) { sound.long = machines(sound.long, sound.toneAt, lines('sound-devices.jsonl').filter(r => r.event === 'stood').map(r => ({ at: here(r.at), ms: r.ms }))); for (const h of sound.long) if (!h.machine && h.ms <= START && sound.toneAt + h.at * 1000 < stream.heard[0][0] + 1000) h.start = true;
    // A silence with less than 5 ms of sound behind it is the end of the tone and what rang after it (53104675222, "waits": 22 ms, and 0 ms of tone behind them). It is written down as told, with `end`.
    for (const h of sound.long) if (!h.machine && h.ms <= START && h.at * 1000 + h.ms > sound.lengthMs - 5) h.end = true;
    const its = sound.long.filter(h => h.machine || h.start || h.end); if (its.length) Object.assign(sound, { told: its, longestHoleMs: Math.max(0, ...sound.long.filter(h => !its.includes(h)).map(h => h.ms), ...sound.holesAt.filter(h => h.ms <= 20).map(h => h.ms)), holesAt: sound.holesAt.filter(h => !its.some(o => o.at === h.at && o.ms === h.ms)) }); }
  // How busy the machine was while the tone was there, by the second: its mean, its most, and in the busiest second by whom.
  const loads = lines('sound-devices.jsonl').filter(r => r.event === 'busy' && here(r.at) > (sound.toneAt ?? since) && here(r.at) < (sound.toneEndAt ?? now()) + 1000).sort((a, b) => b.percent - a.percent), busy = loads.length ? { upMinutes: Math.round(uptime() / 6) / 10, mean: Math.round(loads.reduce((s, r) => s + r.percent, 0) / loads.length), over70: loads.filter(r => r.percent > 70).length, most: loads[0].percent, by: loads[0].top } : undefined;
  if (changed && sound.toneAt) { const v = change(sound.long, sound.toneAt, ...changed); for (const h of v.its) h.change = true; sound.changeMs = v.ms; sound.otherHoles = v.rest.filter(h => !h.machine && !h.start && !h.end).map(h => ({ at: h.at, ms: h.ms })); }
  const { toneAt, toneEndAt, long, ...rest } = sound, installs = fresh && program.uses.some(u => isOurs_(u.name)); doing = ''; if (installs) fresh = false;
  // What the speaker itself wrote down beside each hole, and in all while the tone was there.
  if (toneAt) { const zero = unix(toneAt); rest.holesAt = sound.holesAt.map(h => ({ ...h, beside: beside(zero + h.at * 1000 - 400, zero + h.at * 1000 + h.ms + 400, zero + h.at * 1000) })); rest.device = {}; for (const row of beside(zero - 200, unix(toneEndAt) + 100)) { const key = row.split(' ')[1]; if (key.startsWith('250/9')) rest.device[key] = (rest.device[key] ?? 0) + 1; } }
  if (toneAt && process.env.SPEAKER_BESIDE && !installs) for (const s of stretches(program.uses, sound)) appendFileSync(process.env.SPEAKER_BESIDE, JSON.stringify({ part: parts.join(), step: playing.name, load: hole === null ? 'changes' : load, ...s }) + '\n');
  const value = { ...(installs ? { installs } : {}), machine: busy, audio: format(), program: { ...program, playsAt: undefined, endsAt: undefined, uses: undefined, ...(program.playsAt === null ? {} : { playsMs: Math.round(program.playsAt - (from ?? playing.began)) }) }, ...(toneAt && program.playsAt !== null ? { delayMs: Math.round(toneAt - program.playsAt) } : {}), ...(toneEndAt && program.endsAt ? { endsEarlyMs: Math.round(program.endsAt - toneEndAt) } : {}), sound: rest };
  writeFileSync(file(`packets-${n}-${playing.name}.json`), JSON.stringify(pieces.map(p => [+p.at.toFixed(2), p.pts, p.pcm.length / 2])));
  const wrong = [...(program.playsAt !== null && program.code !== 0 ? [`the program gave up after ${Math.round(program.played * 1000)} ms of sound (${program.heard.join(', ')})`] : []), ...(program.playsAt === null ? [`the program found no sound device (${program.heard.join(', ')})`] : []), ...faults(sound, hole === null || installs ? { hole: Infinity } : { playedMs: lasts(program) - (joined && toneAt && program.playsAt ? Math.max(0, toneAt - program.playsAt) : 0), hole, off, longer: (joined ? 1000 : off) + program.played * 1000 - lasts(program) }), ...(program.late ? [`the program itself was late ${program.late} times`] : [])];
  // Every recording is kept, of a step that passed too: whether a hole is silence, lost sound or only a wrong time can be told by the wave alone (53109006726 had one recording for three places).
  if (sound.packets) wav(`heard-${n}-${playing.name}.wav`, pieces); if (wrong.length) fail(wrong.join('; '), value); return value;
}
// A step that failed may have left its stream: it ends first.
const begin = async (options = {}) => { doing = 'the end of the stream before'; await end(); doing = 'one display'; await oneDisplay(); doing = 'connect'; const began = now(); stream = await connect(1280, 720, { opus: true, hear: true, ...options }); doing = ''; return { began, firstPictureMs: stream.firstPictureMs }; };
const end = async () => { if (!stream) return null; const closed = stream.closed ?? await stream.stop(); return closed; };
// Ends the stream whatever was found, and only then says that no speaker had been there.
const endIt = async (had = true) => { const none = had ? await there().then(() => null, error => error) : null, closed = await end(); return { none, closed }; };
const plugged = since => defaults(since).some(r => /Multitap/.test(r.name ?? '')), there = async () => { const v = await desk('list'); if (!ours(v).some(o => o.here)) fail('no speaker was there: that nothing is left of it proves nothing', shown(v)); return v; };
const left = v => { const now_ = ours(v).filter(o => o.here); if (now_.length || active(v).some(o => /Multitap/.test(o.name ?? ''))) fail('the speaker is still there', shown(v)); return shown(v); };
// The tone is heard as soon as the program plays and there is a stream.
const soon = (value, firstPictureMs) => { const late = value.sound.firstToneMs - Math.max(firstPictureMs, value.program.playsMs); if (late > 300) fail(`the tone comes ${late} ms after the picture and the program`, { firstPictureMs, ...value }); };
// Connects while a program is waiting for a device, as a browser with a page that plays does; the time of the first sound counts from the press of Connect.
const waits = (name, seconds, judged, options) => step(name, async () => {
  const playing = play(name, seconds, { limit: able ? 25 : 15 }); await sleep(2000); const { began, firstPictureMs } = await begin(options); const value = await hear(playing, { from: began, joined: true, ...judged }).catch(error => { if (error.value) Object.assign(error.value, { firstPictureMs, defaults: changes(began) }); throw error; });
  soon(value, firstPictureMs); if (value.installs && value.sound.firstToneMs > FRESH) fail(`the first sound ever came ${value.sound.firstToneMs} ms after the press of Connect`, value); return { firstPictureMs, ...value, defaults: changes(began), seen: stream.devices?.map(d => [Math.round(d.at - began), d.there]) };
});
const leave = name => step(name, async () => { const { none, closed } = await endIt(), from = now(), v = await gone(); if (none) throw none; return { closed: closed?.code, goneMs: Math.round(now() - from), ...left(v.left) }; });
const audio = on => powershell(on ? "Set-Service Audiosrv -StartupType Automatic; Start-Service Audiosrv" : 'Stop-Service Audiosrv -Force');
const program = async () => { const v = await desk('work', 'MultitapHost', 'audiodg'), mine = v.processes.filter(p => p.name === 'MultitapHost'), service = mine.filter(p => p.session === 0).sort((a, b) => (b.threads ?? 0) - (a.threads ?? 0))[0]; return { v, service, others: mine.filter(p => p !== service), engine: v.processes.filter(p => p.name === 'audiodg') }; };
// A minute of the tone on the machine's own device, which stays: what the speaker is compared with.
const minute = name => step(name, async () => { await begin(); await sleep(1500); const v = await hear(play(name.replaceAll(' ', '-'), 60)); if (v.program.device.some(isOurs_)) fail('it went to the speaker', v); await end(); return v; });
const back = () => until('the Host at the server', 90_000, async () => { const { host } = await state(); return host?.connected && host.capabilities?.streaming; }, 200);
// The desktop never needed the speaker, as far as the Host knows.
const forget = name => step(name, async () => { if (!able) return 'nothing to forget'; await powershell('Stop-Service MultitapHost -Force; $f = "$env:ProgramData\\Multitap\\Host\\private\\virtual-speaker.json"; if (Test-Path $f) { Remove-Item $f -Force }; Start-Service MultitapHost'); await back(); return true; });

const watching = spawn(exe, ['watch', file('sound-devices.jsonl'), file('sound-watch-end')], { stdio: 'ignore', windowsHide: true }); spawn(exe, ['turn', file('sound-turns.jsonl'), file('sound-watch-end')], { stdio: 'ignore', windowsHide: true }).unref(); let first = null;
await step('before', async () => {
  // Its first start takes Windows some seconds (8 s on a fresh Windows 11), in which this viewer would not answer the server.
  spawnSync(process.env.FFMPEG || 'ffmpeg', ['-version'], { windowsHide: true });
  await signIn(); const d = await desktop(), v = first = await desk('list'); const value = { ...shown(v), asked: v.asked, builder: v.builder, sound: v.nodes.filter(o => o.here && !/^USB/i.test(o.id)).map(o => o.name), host: `${process.env.HOST_VERSION} ${which}`, kind: process.env.PROBE_PC === '1' ? 'pc' : 'vm', speaker: d.host?.capabilities?.virtualSpeakerProtocol ?? null, list: d.audio ?? null, opus: d.host?.capabilities?.audioCodecProtocol ?? null };
  // A server from before the speaker does not pass the capability on: then the program's own name says it.
  able = which !== 'released' || value.speaker !== null; if (v.audio !== 'Running') fail('Windows Audio does not run', value); if (!parts.some(p => p === 'goes' || p === 'field' || p === 'own' || p === 'letgo' || p === 'lost' || p === 'size' || p === 'judge') && !process.env.SPEAKER_OWN && active(v).length) fail('Windows has a sound device: this proves nothing', value); if (ours(v).some(o => o.here)) fail('a speaker is plugged in before the first stream', value); value.fresh = fresh = able && !ours(v).length; return value;
});
// Something moves on the desktop while `work` runs. A desktop at rest sends one picture a second, so a step that waits for pictures says nothing there (run 53099149769, "size and cut").
const moves = async work => {
  const picture = process.env.SPEAKER_SCREEN ? spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', process.env.SPEAKER_SCREEN, '-Out', out], { stdio: 'ignore', windowsHide: true }) : null;
  try { if (picture) { const from = stream.frames; await until('a moving picture', 20_000, () => stream.live() && stream.frames > from + 60); } return await work(); } finally { picture?.kill(); }
};
if (parts.includes('hear')) {
  await waits('waits', 10, {});
  await step('minute', async () => { const v = await hear(play('minute', 60)); return v; });
  await step('once', () => hear(play('once', 5, { once: true })));
  await leave('end');
  // The desktop that needed it once has it from the beginning.
  await waits('second', 10, {});
  // The same stream goes on over a new size and a line that breaks: the speaker stays. How long the sound is away is told, not judged here.
  await step('size and cut', () => moves(async () => {
    await there(); const from = now(), playing = play('size-and-cut', 16); await sleep(4000); const sized = await stream.size(1600, 900); await sleep(3000); const cutMs = await stream.cut();
    const v = await hear(playing, { hole: null }), value = { sized, cutMs, ...v, defaults: changes(from) }; if (value.defaults.length) fail('Windows had another default meanwhile', value); return value;
  }));
  await leave('second end');
  await waits('pcm', 10, {}, { opus: false });
  if (process.env.SPEAKER_SCREEN) await step('moving', () => moves(async () => { const from = stream.frames, began = now(), v = await hear(play('moving', 30)); return { fps: +((stream.frames - from) * 1000 / (now() - began)).toFixed(1), ...v }; }));
  await leave('last end');
  // A window for each of two monitors: the sound of such a stream takes another way through the Host.
  await step('two monitors', async () => { await end(); await twoDisplays(); const playing = play('two', 10, { limit: 20 }); await sleep(1000); const began = now(); stream = await connectBoth([[1280, 720], [1024, 768]], { hear: true }); const v = await hear(playing, { from: began, joined: true }); soon(v, stream.firstPictureMs); return { firstPictureMs: stream.firstPictureMs, ...v, defaults: changes(began) }; });
  await leave('two monitors end');
}
if (parts.includes('off')) {
  await step('no Windows Audio', async () => {
    await audio(false); const { began } = await begin(), playing = play('off', 2, { limit: 12 }); await sleep(12_000); const v = await desk('list'), value = { ...shown(v), audio: stream.info.audio, seen: stream.devices?.map(d => [Math.round(d.at - began), d.there]) ?? null }; playing.stop();
    if (v.audio === 'Running') fail('the service runs again: this proves nothing', value); if (!able) fail('this Host has no speaker to plug in: that none came proves nothing', value); if (ours(v).some(o => o.here)) fail('a speaker was plugged in', value); value.rows = (await told()).slice(-8);
    // What the Host says of it: nothing was plugged in (stage 4), because Windows' sound service does not run (cause 2).
    if (able && !(await rowsOf(313)).some(r => r.values.stage === 4 && r.values.cause === 2)) fail('no row says that the sound service does not run', value); return value;
  });
  // The service comes back under the same stream: then Windows does say that there is none.
  await step('Windows Audio again', async () => { const from = now(); await audio(true); const v = await hear(play('again', 5, { limit: 20 })); return { ...v, defaults: changes(from) }; });
  await leave('off end');
}
if (parts.includes('life')) {
  const rounds = Number(process.env.SPEAKER_ROUNDS || 30), rows = []; let same = null;
  await step(`${rounds} rounds`, async () => {
    for (let k = 0; k < rounds; k++) {
      const { began, firstPictureMs } = await begin({ hear: k % 5 === 0 }), row = { k, firstPictureMs }; rows.push(row);
      row.readyMs = await until('a default device', able ? 12_000 : 2000, () => defaults(0).at(-1)?.id, 30).then(() => Math.round(defaults(0).at(-1).at - began), () => null);
      if (k % 5 === 0) { const v = await hear(play(`round${k}`, 1.5, { limit: 3 })).catch(error => ({ wrong: String(error.message) })); row.heard = v.wrong ?? v.sound.longestHoleMs; }
      await end(); const from = now(); row.goneMs = await gone().then(() => Math.round(now() - from), error => String(error.message));
      const { service, others } = await program(); Object.assign(row, { handles: service?.handles, threads: service?.threads, processes: others.length }); console.log('       ', JSON.stringify(row)); save();
    }
    const v = await desk('list'), early = rows[Math.min(3, rows.length - 1)], late = rows.at(-1), value = { rows, after: shown(v), remembered: { speakers: ours(v).length, outputs: v.outputs.length, before: first.outputs.length } };
    const never = rows.filter(r => r.readyMs === null).length, stayed = rows.filter(r => typeof r.goneMs === 'string').length, wrong = rows.filter(r => typeof r.heard === 'string').map(r => `${r.k}: ${r.heard}`);
    const bad = [...(never ? [`no device in ${never} of ${rounds}`] : []), ...(stayed ? [`it stayed after ${stayed}`] : []), ...(late.handles > early.handles + 15 ? [`handles ${early.handles} to ${late.handles}`] : []), ...(late.threads > early.threads + 3 ? [`threads ${early.threads} to ${late.threads}`] : []), ...(ours(v).length > 2 ? [`Windows remembers ${ours(v).length} speakers`] : []), ...wrong]; if (bad.length) fail(bad.join('; '), value); return value;
  }, 60 + rounds * 50);
  // One connection right after the other: the speaker may stay, and there is sound in each.
  await step('at once', async () => { const list = []; for (let k = 0; k < 4; k++) { const { began } = await begin(), v = await hear(play(`atonce${k}`, 2)); list.push({ playsMs: v.program.playsMs, hole: v.sound.longestHoleMs, defaults: changes(began) }); await end(); } return list; }); await leave('at once end');
  const heard = async name => { await back(); const { began } = await begin(), v = await hear(play(name, 3, { limit: 15 })); return { defaults: changes(began), sound: v.sound, program: v.program }; };
  const under = async (name, kill, how) => {
    await step(name, async () => { await begin(); const playing = play(name.replaceAll(' ', '-'), 20, { limit: 5 }); await until('the program to play', 8000, () => playing.first('plays'), 50).catch(() => 0); await sleep(1500); await there(); const was = (await program()).service?.pid, from = now(); await kill(); const killMs = Math.round(now() - from), v = await how(from); playing.stop(); return { was, killMs, ...v, defaults: changes(from), program: playing.rows().filter(r => ['lost', 'none', 'moved', 'plays'].includes(r.event)).map(r => `${Math.round(here(r.at) - from)} ${r.event}`) }; });
    await step(`${name}, then again`, () => heard(name.replaceAll(' ', '-') + '-again')); await leave(`${name} end`);
  };
  const empty = async from => { const v = await gone(15_000); return { goneMs: Math.round(now() - from), closed: stream.closed, ...left(v.left) }; };
  await under('service stopped', () => powershell('Stop-Service MultitapHost -Force'), async from => { const v = await empty(from); await powershell('Start-Service MultitapHost'); await back(); return v; });
  // Killed under it: whatever becomes of the stream, the speaker goes with it and the next one has sound.
  await under('worker killed', () => powershell("Get-CimInstance Win32_Process -Filter \"Name='MultitapHost.exe'\" | Where-Object CommandLine -like '*--worker --pipe*' | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }"), async from => { const went = gone(15_000).then(() => Math.round(now() - from), error => String(error.message)); await sleep(6000); const closed = stream.closed ?? null; if (!stream.closed) await stream.stop().catch(() => 0); const value = await empty(from); return { ...value, goneMs: await went, closedByIt: closed }; });
  await under('service killed', async () => { const { service } = await program(); await powershell(`Stop-Process -Id ${service.pid} -Force`); }, async from => { const v = await gone(15_000).catch(error => ({ stayed: String(error.message) })), goneMs = Math.round(now() - from), by = (await program()).service?.pid ?? null; if (!by) await powershell('Start-Service MultitapHost'); await back(); return { goneMs, stayed: v.stayed, startedByItself: !!by, ...left((await gone(15_000)).left) }; });
}
if (parts.includes('idle')) await step('idle', async () => {
  // Streams of a still desktop with sound and without, in turn: with sound the speaker is plugged in and nothing plays. Processor time in thousandths of one processor.
  const rows = []; for (const sound of [true, false, false, true, true, false]) {
    await begin({ audio: sound, hear: false }); await sleep(6000); const a = await program(), from = a.v; await sleep(20_000); const b = await program(), span = b.v.at - from.at, used = (x, y) => Math.round((y.reduce((s, p) => s + (p.cpuMs ?? 0), 0) - x.reduce((s, p) => s + (p.cpuMs ?? 0), 0)) / span * 1e4) / 10;
    rows.push({ sound, device: defaults(0).at(-1)?.name ?? null, service: used([a.service], [b.service]), worker: used(a.others, b.others), engine: used(a.engine, b.engine), machine: Math.round((b.v.busyMs - a.v.busyMs) / (b.v.allMs - a.v.allMs) * 1000) / 10 }); console.log('       ', JSON.stringify(rows.at(-1))); await end(); await gone().catch(() => 0);
  }
  const mean = (kind, what) => { const v = rows.filter(r => r.sound === kind).map(r => r[what]); return Math.round(v.reduce((a, b) => a + b, 0) / v.length * 10) / 10; }, value = { rows, with: {}, without: {} }; for (const what of ['service', 'worker', 'engine', 'machine']) { value.with[what] = mean(true, what); value.without[what] = mean(false, what); }
  if (rows.some(r => r.sound && !r.device)) fail('no speaker was plugged in: this proves nothing of it', value); if (rows.some(r => !r.sound && r.device)) fail('a stream without sound had a device', value); if (value.with.service - value.without.service > 10) fail(`the service uses ${value.with.service} instead of ${value.without.service} thousandths of a processor`, value); return value;
}, 480);
// Where Windows never saw the speaker: the one time it installs it, and the connection after that.
if (parts.includes('first')) {
  if (!fresh) await step('a Windows that never saw the speaker', () => fail('this one did: nothing is shown', shown(first)));
  await waits('first ever', 14, {}); await leave('first ever end'); await waits('the next one', 10, {}); await leave('the next one end');
}
if (parts.includes('load')) {
  await step('load: connect', async () => { const { began, firstPictureMs } = await begin(); await until('a default device', able ? 12_000 : 3000, () => defaults(0).at(-1)?.id, 50).catch(() => 0); await sleep(3000); return { firstPictureMs, kind: process.env.PROBE_PC === '1' ? 'pc' : 'vm', device: defaults(0).at(-1)?.name ?? null, defaults: changes(began) }; });
  for (const name of ['rest', 'game', 'full', 'rest again']) await step(name, async () => {
    const seconds = name === 'game' ? 60 : 20, full = name === 'full', works = () => spawn(exe, ['load', String(seconds + (full ? 30 : 6)), full ? '100' : '70'], { stdio: 'ignore', windowsHide: true }); let busy = name === 'game' ? works() : null, loaded = now(); if (busy) await sleep(1000);
    const a = (await program()).v, arrives_ = LIMITS[name.split(' ')[0]]; load = name.split(' ')[0]; const playing = play(name.replace(' ', '-'), seconds), during = playing.over.then(async () => { if (full) busy?.kill(); const d = (await program()).v; busy?.kill(); return d; });
    if (full) { await until('the program to play', 8000, () => playing.first('plays'), 20); await sleep(1000); loaded = now(); busy = works(); }
    let v, wrong = []; try { v = await hear(playing, { hole: Infinity, off: Infinity }); } catch (error) { v = error.value; if (!v) throw error; wrong.push(error.message); } const b = await during; load = 'rest';
    const { sound } = v, breaks = (sound.holes ?? 0) + (sound.jumps ?? 0), arrives = v.program.played ? Math.round(sound.soundMs / lasts(v.program) * 1000) / 1000 : 0, value = { kind: process.env.PROBE_PC === '1' ? 'pc' : 'vm', busy: Math.round((b.busyMs - a.busyMs) / (b.allMs - a.allMs) * 100), breaks, over20: sound.over20, arrives, missing: sound.missing ?? 0, ...v };
    if (arrives_ === null) { value.processors = cpus().length; value.stepMs = Math.round(now() - loaded); value.told = wrong; return value; } value.startMs = Math.round(playing.began - loaded); if (value.startMs > 6000) wrong.push(`the tone began ${value.startMs} ms after the load: this machine held the test up`); if (busy && (value.busy < 55 || value.busy > 92)) wrong.push(`the machine was ${value.busy} % busy, not as with a game`); if (sound.longestHoleMs > HOLE) wrong.push(`a hole of ${sound.longestHoleMs} ms`); if (!(arrives >= arrives_)) wrong.push(`${arrives} of it arrived`); if (wrong.length) fail(wrong.join('; '), value); return value;
  });
  await step('load: end', async () => { await end(); return process.env.SPEAKER_OWN ? null : left((await gone()).left); });
}
if (parts.includes('field')) {
  // First each as if for the first time, then as on a desktop that needed the speaker before. The limits are of 2027-01-01, before the first run: with no
  // device the tone is heard within 10 s of the press of Connect, the next time within 3 s; where one goes, the tone is away for 4.2 s at most, the next time for 1 s. (It was 3 s for a Host that told the
  // need 0.3 s after the device had gone. Since 2027-01-01 it waits 1.5 s where the stream had a device: 1.2 s more, written before the first run of such a Host.) The machine's own card plays for a minute before all that and after it.
  const own = first.outputs.find(o => o.id === first.default), cases = [];
  const there_ = async on => { await desk('show', own.id, on ? '1' : '0'); await until(on ? 'its own device' : 'no device', 15_000, async () => { const d = await desk('list'); return on ? d.default === own.id : d.default === null; }, 250); };
  // The tone is playing, or waits for a device, when Connect is pressed.
  const told_ = (name, seconds, work) => step(name, async () => {
    const one = { name, from: Date.now() }, playing = play(name.replaceAll(' ', '-'), seconds, { limit: 25 }); cases.push(one); await sleep(1500); const { began, firstPictureMs } = await begin(), add = { firstPictureMs }, more = () => ({ ...add, defaults: changes(began), seen: stream.devices?.map(d => [Math.round(d.at - began), d.there]) });
    try { const v = await work(playing, began, add); return { ...more(), ...v }; } catch (error) { error.value = { ...more(), ...error.value }; throw error; } finally { one.to = Date.now(); }
  });
  const none = (name, most) => told_(name, 10, async (playing, began) => { const v = await hear(playing, { from: began, joined: true }); if (v.sound.firstToneMs > (v.installs ? FRESH : most)) fail(`the tone is heard ${v.sound.firstToneMs} ms after the press of Connect`, v); return v; });
  const comes = (name, had, held, most) => told_(name, 14, async (playing, began, add) => {
    const answer = await desk('flap', own.id, had ? '1' : '0', had ? '10' : '9', String(held)), goneMs = Math.round(here(answer.goneAt) - began); Object.assign(add, { changesFromMs: Math.round(here(answer.at) - began), changesMs: answer.changes, goneMs });
    const v = await hear(playing, { from: began, hole: most, off: Infinity, changed: [began + add.changesFromMs, goneMs - add.changesFromMs + most, true] }), lost = Math.round(v.program.played * 1000 - v.sound.soundMs), later = v.sound.holesAt.filter(h => h.ms > HOLE && v.sound.firstToneMs + h.at * 1000 > goneMs + most);
    if (later.length) fail(`${later.length} holes long after the device had gone`, v); if (v.endsEarlyMs > 1000) fail(`the sound ended ${v.endsEarlyMs} ms before the program did`, v); if (!had && lost > 1000) fail(`${lost} ms of what the program played did not arrive`, v); return { lost, ...v };
  });
  if (!own) await step('its own device', () => fail('Windows has no output device of its own here', shown(first))); else {
    await minute('its own card'); await step('no device', () => there_(false)); await none('none', 10_000); await leave('none end'); await none('none again', 3000); await leave('none again end');
    await forget('forget'); await comes('comes for 1 s', false, 1000, 4200); await leave('comes end'); await comes('comes again', false, 1000, 1000); await leave('comes again end');
    await forget('forget again'); await step('its own device', () => there_(true)); await comes('goes after 2.1 s', true, 2100, 4200); await leave('goes end'); await step('its own device again', () => there_(true)); await comes('goes again', true, 2100, 1000); await leave('goes again end'); await step('its own device at the end', () => there_(true)); await forget('forget at the end'); await minute('its own card at the end');
  }
  // Whether this was what the real PC wrote down: without a device the capture itself says "started" (297 stage 1, active) and nothing of a failure (stage 2), and no speaker is muted (298).
  await step('as in the records', async () => {
    await sleep(1000); const rows = await rowsOf(297, 298, 313), value = cases.map(c => { const mine = rows.filter(r => Date.parse(r.time) >= c.from && Date.parse(r.time) <= c.to + 4000), times = mine.filter(r => r.values.action === 297 && r.values.stage === 4).map(r => Date.parse(r.time));
      return { name: c.name, changesIn100Ms: Math.max(0, ...times.map(t => times.filter(o => o >= t && o <= t + 100).length)), rows: mine.map(r => `${Date.parse(r.time) - c.from} ${r.values.action}/${r.values.stage}${r.values.cause ? ' cause ' + r.values.cause : ''}${r.values.readyMs !== undefined ? ' ready ' + r.values.readyMs : ''}${r.values.runSeconds !== undefined ? ' ran ' + r.values.runSeconds : ''}`) }; });
    const other = value.filter(c => c.name.startsWith('none') && (!c.rows.some(r => / 297\/1/.test(r)) || c.rows.some(r => / (297\/2|298\/)/.test(r)))); if (!value.length || other.length) fail(`not as on the real PC: ${other.map(c => c.name).join(', ')}`, value); return value;
  });
}
if (parts.includes('own')) { await forget('forget'); await minute('its own card'); } // a desktop that needed the speaker before has it from the first moment, its own card beside it
if (parts.includes('judge')) await step('beside its own device', () => {
  const path = process.env.SPEAKER_BESIDE, rows = path && existsSync(path) ? readFileSync(path, 'utf8').split('\n').filter(Boolean).map(l => JSON.parse(l)) : [], { loads, wrong } = compare(rows, isOurs_, name => /High Definition Audio/.test(name)), value = { loads, holes: rows.filter(r => r.holes.length).map(r => `${r.part} ${r.step} ${r.load} ${r.name}: ${r.holes.join(' ')} in ${r.seconds} s`), told: rows.filter(r => r.told).map(r => `${r.part} ${r.step} ${r.load} ${r.name}: ${r.told.join(' ')}`) };
  if (!rows.some(r => isOurs_(r.name))) fail('no tone went to the speaker', value); if (wrong.length) fail(wrong.join('; '), value); return value;
});
// Two silences of 31 ms at a change of the picture's size (53104675222, 53109006726: "size and cut" of a local PC), 0.5 s apart. Four changes, 8 s from each other, in a tone that goes on. Told only: every hole
// from 10 ms on against each change and each row in which the Host says that its capture began. Any Host and any device.
if (parts.includes('size')) {
  await step('connect', async () => { const { firstPictureMs } = await begin(); await sleep(4000); return { firstPictureMs, ...shown(await desk('list')) }; });
  await step('four sizes', () => moves(async () => {
    const playing = play('sizes', 38), sizes = []; await sleep(4000); for (const [w, h] of [[1600, 900], [1280, 720], [1600, 900], [1280, 720]]) { const asked = now(); let v; try { v = await stream.size(w, h); } catch (error) { v = { error: String(error.message).slice(0, 200) }; } sizes.push({ to: `${w}x${h}`, asked, ...v }); await sleep(Math.max(0, asked + 8000 - now())); }
    const v = await hear(playing, { hole: null }), toneAt = here(playing.first('plays').at) + v.delayMs, from = sizes[0].asked - 500, rows = (await rowsOf(297)).map(r => ({ at: here(Date.parse(r.time)), stage: r.values.stage })).filter(r => r.at > from);
    return { sizes: sizes.map(s => ({ ...s, asked: Math.round(s.asked - toneAt), holes: v.sound.holesAt.filter(h => h.ms >= 10 && h.at * 1000 > s.asked - toneAt - 300 && h.at * 1000 < s.asked - toneAt + 4000).sort((a, b) => a.at - b.at).map(h => `${h.ms} ms, ${Math.round(h.at * 1000 - (s.asked - toneAt))} after it`), rows: rows.filter(r => r.at > s.asked - 300 && r.at < s.asked + 4000).map(r => `297/${r.stage} ${Math.round(r.at - s.asked)}`) })), ...v };
  }));
  await step('end', async () => { await end(); await gone().catch(() => 0); return true; });
}
// Sound that is lost at a machine that is not busy (53109006726, a virtual machine: 20 to 27 ms, once in one or two minutes). Minutes of the tone with a stream, and beside it a program of our own that hears
// the same output the same way: what both miss at the same moment Windows had lost, what only the stream misses was lost by the Host. Told only.
if (parts.includes('lost')) {
  const minutes = Number(process.env.SPEAKER_MINUTES || 3); await step('connect', async () => { const { firstPictureMs } = await begin(); await sleep(3500); const d = await desk('list'); return { firstPictureMs, ...shown(d) }; });
  for (let k = 1; k <= minutes; k++) await step(`lost ${k}`, async () => {
    const ends = file(`listen-end-${k}`), logs = [`listen-first-${k}.jsonl`, `listen-plain-${k}.jsonl`], ears = logs.map((log, i) => spawn(exe, ['listen', file(log), ends, ...(i ? ['plain'] : [])], { stdio: 'ignore', windowsHide: true })); await sleep(800);
    try { const playing = play(`lost-${k}`, 60); const v = await hear(playing, { hole: Infinity, off: Infinity }); writeFileSync(ends, ''); await sleep(600); const toneAt = here(playing.first('plays').at) + v.delayMs, row = r => ({ at: Math.round(here(r.at) - toneAt) / 1000, ms: Math.round(r.ms * 10) / 10 });
      const ear = log => { const its = lines(log); return { lost: its.filter(r => r.event === 'lost' || r.event === 'silent').map(r => ({ ...row(r), what: r.event })), told: its.filter(r => r.event === 'told').map(r => ({ ...row(r), flags: r.flags })), longestWaitMs: Math.max(0, ...its.filter(r => r.event === 'second').map(r => r.longestWaitMs)), seconds: its.filter(r => r.event === 'second').length, refused: its.find(r => r.event === 'refused')?.error }; };
      return { device: v.program.device, stream: v.sound.holesAt.filter(h => h.ms > 3).sort((a, b) => a.at - b.at), first: ear(logs[0]), plain: ear(logs[1]), ...v };
    } finally { writeFileSync(ends, ''); setTimeout(() => ears.forEach(ear => ear.kill()), 1000).unref(); }
  });
  await step('end', async () => { await end(); await gone().catch(() => 0); return true; });
}
// Where a hole comes from that has nothing to do with the load (53104675222 and 53109006726, "a minute with its own": 31.3 ms, 19.6 s after the tone had moved from the own card to the speaker). The tone
// moves from one device to another as the connection begins, and both stay. left: the program lets go of its stream at the first device only some time later, as .NET cleans up; freed: at once; held: another
// program has a silent stream there and lets go of it after 30 s. SPEAKER_LETS_GO two: two outputs of this Windows alone (any Host can be asked); speaker: from the own card to the speaker, by itself.
// Told only: every hole, and how long after Connect each of these things happened.
if (parts.includes('letgo')) {
  const two = process.env.SPEAKER_LETS_GO === 'two', card = active(first).find(o => /High Definition Audio/.test(o.name ?? '')), other = active(first).find(o => o !== card && !isOurs_(o.name));
  const moves = (name, seconds, from, to, { frees = false, holds = 0 } = {}) => step(name, async () => {
    if (two) { await desk('choose', from.id); await sleep(1500); } const held = holds ? spawn(exe, ['hold', file(`hold-${name.replaceAll(' ', '-')}.jsonl`), from.id, String(holds)], { stdio: 'ignore', windowsHide: true }) : null; if (held) await sleep(700);
    if (frees) process.env.TONE_FREES = '1'; const playing = play(name.replaceAll(' ', '-'), seconds, { limit: 15 }); delete process.env.TONE_FREES; await sleep(1500); const { began } = await begin(); let chose = null; if (two) { await sleep(200); chose = await desk('choose', to.id); }
    try {
      const v = await hear(playing, { from: began, hole: Infinity, off: Infinity }), rows = [...playing.rows(), ...(held ? lines(`hold-${name.replaceAll(' ', '-')}.jsonl`) : [])].filter(r => ['plays', 'moved', 'freed', 'stopped', 'holds', 'letGo', 'refused'].includes(r.event)).map(r => [r.event, Math.round(here(r.at) - began)]);
      return { rows, holes: v.sound.holesAt.filter(h => h.ms > 15).map(h => ({ ms: h.ms, afterConnect: Math.round(v.sound.firstToneMs + h.at * 1000) })).sort((a, b) => a.afterConnect - b.afterConnect), ...v, defaults: changes(began), chose };
    } finally { held?.kill(); }
  });
  const over = name => step(name, async () => { const { none } = await endIt(!two && able); await gone(); if (none) throw none; return true; });
  if (!card || (two && !other)) await step('two devices', () => fail('this Windows has no two outputs', shown(first))); else if (two) {
    for (const [name, seconds, from, to, how] of [['left to card', 40, other, card], ['freed to card', 40, other, card, { frees: true }], ['held to card', 54, other, card, { frees: true, holds: 32 }], ['left to card again', 40, other, card], ['left to headset', 40, card, other]]) { await moves(name, seconds, from, to, how); await over(name + ' end'); }
  } else {
    await forget('forget'); await step('needs it once', async () => { await desk('show', card.id, '0'); try { const playing = play('needs', 8, { limit: 15 }); await begin(); return await hear(playing, { hole: Infinity, off: Infinity }); } finally { await endIt(true).catch(() => 0); await desk('show', card.id, '1'); await sleep(4000); } });
    for (const [name, seconds, how] of [['left', 40], ['freed', 40, { frees: true }], ['held', 54, { frees: true, holds: 32 }], ['left again', 40]]) { await moves(name, seconds, card, null, how); await over(name + ' end'); await sleep(2000); }
  }
}
if (parts.includes('goes')) {
  const how = process.env.SPEAKER_GOES || 'hidden', own = first.outputs.find(o => o.id === first.default), card = first.nodes.find(o => o.here && /^HDAUDIO/i.test(o.id)), press = words => fetch('http://10.0.2.2:8000/press', { method: 'POST', body: words }).then(v => { if (!v.ok) throw Error(words + ' ' + v.status); });
  const broken = how === 'pulled'; // the virtual machine's own USB headset is silent for 2 s in every 8: only the time after it is looked at, and it comes back under another name
  const away = { hidden: () => desk('show', own.id, '0'), card: () => desk('card', card.id, '0'), pulled: () => press('!unplug') }[how], home = { hidden: () => desk('show', own.id, '1'), card: () => desk('card', card.id, '1'), pulled: () => press('!plug') }[how];
  const isBack = async () => { const v = await until('the own device to be the default again', 15_000, async () => { const d = await desk('list'); return (d.default === own.id || (broken && d.default && !isOurs_(d.defaultName))) && d; }, 250); return v.ms; };
  // SPEAKER_TIMES (job-speaker-hidden): only the device that goes, at least so many times and until Windows has been up for SPEAKER_UNTIL minutes, with a longer tone. In 53104675222 the speaker ran slow
  // for some 20 s (holes of up to 200 ms) 13.4 minutes after Windows had started, in the other machine of that run after 13.2; what took the processors is in every step's line (machine).
  const times = Number(process.env.SPEAKER_TIMES || 0), until_ = Number(process.env.SPEAKER_UNTIL || 0) * 60;
  // The tone is playing when the connection begins. `most`: the longest it may be gone; but for that one hole it has to be whole.
  const loses = (name, most) => step(name, async () => {
    const playing = play(name.replaceAll(' ', '-'), times ? 40 : 14, { limit: 20 }); await sleep(1500); const { began, firstPictureMs } = await begin(); await sleep(1700); const went = now(), answer = await away();
    const v = await hear(playing, { from: began, hole: most + (broken ? 4000 : 0), off: Infinity, changed: [went, most + (broken ? 4000 : 0)] }).catch(error => { if (error.value) Object.assign(error.value, { how, firstPictureMs, wentMs: Math.round(went - began), defaults: changes(began), seen: stream.devices?.map(d => [Math.round(d.at - began), d.there]) }); throw error; });
    const value = { how, answer, firstPictureMs, wentMs: Math.round(went - began), ...v, defaults: changes(began), seen: stream.devices?.map(d => [Math.round(d.at - began), d.there]) }, rest = v.sound.otherHoles;
    // Windows says only some 2 s after the virtual machine's headset was pulled out that it is gone. The Host can know it from then on.
    if (broken) { const gone = playing.rows().find(r => ['lost', 'moved'].includes(r.event) && here(r.at) > went); value.toldMs = gone ? Math.round(here(gone.at) - went) : null; const own = v.sound.longestHoleMs - (value.toldMs ?? 0); if (own > most && !v.installs) fail(`${Math.round(own)} ms of silence after Windows had said that the device is gone`, value); }
    if (!v.installs && !broken && v.sound.changeMs > most) fail(`${v.sound.changeMs} ms until the sound was whole again`, value);
    if (v.installs && v.sound.longestHoleMs > FRESH) fail(`a hole of ${v.sound.longestHoleMs} ms`, value); if (rest.length && !v.installs && !broken) fail(`${rest.length} more holes`, value); return value;
  });
  const leaves = (name, had) => step(name, async () => { const { none } = await endIt(had), from = now(); await home(); const ownMs = await isBack(), v = await gone(); if (none) throw none; return { ownMs, goneMs: Math.round(now() - from), ...left(v.left), defaults: changes(from) }; });
  const keeps = (name, seconds, never) => step(name, async () => { const playing = play(name, seconds); await sleep(1500); const { began } = await begin(), v = await hear(playing, { from: began, hole: 100, off: Infinity }), value = { ...v, defaults: changes(began), speaker: plugged(began) }, later = v.sound.holesAt.filter(h => h.ms > HOLE && h.at > 1); if (later.length) fail(`${later.length} holes after the first second`, value); if (v.endsEarlyMs > 200) fail(`the sound ended ${v.endsEarlyMs} ms before the program did`, value); if (never && value.speaker) fail('a speaker was plugged in beside a device that stays', value); return value; });
  if (!own) await step('its own device', () => fail('Windows has no output device of its own here', shown(first))); else if (times) {
    for (let k = 1; k <= times || (uptime() < until_ && k <= 12); k++) { await forget(`forget ${k}`); await loses(`first ${k}`, 4200); await leaves(`first ${k} end`, true); await loses(`again ${k}`, 1000); await leaves(`again ${k} end`, true); }
  } else {
    await forget('forget'); if (!broken) { await keeps('stays', 8, true); await leaves('stays end', false); } await loses('first', 4200); await leaves('first end', true); await loses('again', 1000); await leaves('again end', true);
    // A stream of more than a minute in which the own device stayed: the next one needs no speaker any more.
    if (!broken) { await keeps('a minute with its own', 66, false); await leaves('minute end', true); await keeps('forgotten', 8, true); await leaves('forgotten end', false); }
    // Two outputs, and the person chose the one that Windows would not take by itself: it is still the chosen one afterwards.
    if (how === 'hidden' && process.env.SPEAKER_HEADSET) await step('the chosen one', async () => {
      await press('!plug'); const with2 = (await until('the headset', 30_000, async () => { const d = await desk('list'); return active(d).length > 1 && d; }, 500)).value, other = active(with2).find(o => o.id !== own.id); await desk('choose', own.id); await sleep(1000);
      try { const playing = play('chosen', 12, { limit: 15 }); await sleep(1000); const { began } = await begin(); await sleep(1700); await desk('show', own.id, '0'); await desk('show', other.id, '0'); const v = await hear(playing, { from: began, hole: 4200, off: Infinity }); await end(); await desk('show', other.id, '1'); await desk('show', own.id, '1');
        const ownMs = await isBack(); await gone(); await sleep(3000); const d = await desk('list'), value = { ownMs, ...shown(d), hole: v.sound.longestHoleMs, defaults: changes(began) }; if (d.default !== own.id) fail('another one is the default now', value); return value;
      } finally { await end(); await desk('show', other.id, '1').catch(() => 0); await desk('show', own.id, '1'); await press('!unplug'); }
    });
  }
}
await step('rows', async () => { await sleep(1000); return { rows: await told() }; });
writeFileSync(file('sound-watch-end'), ''); await signOut().catch(() => 0); setTimeout(() => watching.kill(), 1000).unref(); process.exit(steps.every(s => s.ok) ? 0 : 1);
