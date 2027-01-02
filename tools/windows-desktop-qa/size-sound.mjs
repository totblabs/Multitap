// What a change of the picture's size does to the sound. A program at the desktop plays a tone whose pitch says which moment of it is heard (sound.cs, TONE_SWEEP), this viewer asks for one size after
// another as the apps do, and every piece of sound is written down as it came: when, over which path, of which stream run, with its time and its bytes. Nothing is judged here: size-sound-heard.cpp plays
// the trace as an app would and says how long it was silent. listen-<part>.jsonl: what a second program hears of the output device meanwhile (sound.cs, listen): what is lost there as well, Windows lost.
//   node size-sound.mjs <origin> <control> <out folder> <parts>
// parts, with commas: one (24 changes, 6 s apart), fast (6 times five changes in a row, each as soon as the one before shows its first picture), wss (the sound over the WebSocket only), pcm, quiet (nothing
// plays), both (two monitors), warm (a stream and a tone, nothing measured: the speaker's first plugging in). SOUND_EXE is sound.cs, compiled. Never on a machine somebody uses.
import { spawn } from 'node:child_process';
import { createWriteStream, existsSync, readFileSync, writeFileSync } from 'node:fs';
import { constants, setPriority } from 'node:os';
import { join } from 'node:path';
import { connect, connectBoth, now, oneDisplay, out, signIn, signOut, sleep, twoDisplays, until } from './viewer.mjs';

setPriority(constants.priority.PRIORITY_ABOVE_NORMAL); // the viewer is another machine in real life
const parts = (process.argv[5] ?? 'one').split(','), file = name => join(out, name); let failed = 0;
const lines = name => existsSync(file(name)) ? readFileSync(file(name), 'utf8').split('\n').filter(Boolean).map(l => JSON.parse(l)) : [];
// Everything the viewer is told and sent, in order, with the time it came (ms of this process).
function trace(stream, name) {
  const to = createWriteStream(file(`trace-${name}.jsonl`)), t = () => +now().toFixed(3), put = v => to.write(JSON.stringify(v) + '\n'), told = stream.told.bind(stream), media = stream.media.bind(stream); let firsts = new Map();
  const came = (path, data) => {
    const tracks = data.toString('latin1', 0, 4) === 'TVT1', kind = tracks ? data[4] : data[0], head = tracks ? 28 : 12, pts = Number(data.readBigUInt64LE(tracks ? 16 : 4)), epoch = tracks ? data.readUInt32LE(8) : data.readUInt16LE(2);
    if (kind === 2) put({ e: 's', t: t(), p: path, ep: epoch, pts, d: data.subarray(head).toString('base64') });
    else if (kind === 1) { const key = !!(data[tracks ? 5 : 1] & 1), which = `${epoch}/${tracks ? data[6] : 0}`; put({ e: 'v', t: t(), p: path, ep: epoch, pts, k: key ? 1 : 0, n: data.length, ...(tracks ? { id: data[6] } : {}) }); if (key && !firsts.has(which)) firsts.set(which, now()); }
  };
  // What is there already of this stream.
  put({ e: 'info', t: t(), ep: (stream.layout?.topologyEpoch ?? stream.info?.epoch) ?? 0, audio: (stream.layout ?? stream.info)?.audio, first: true, origin: performance.timeOrigin });
  stream.told = value => { if (['stream.info', 'stream.tracks.info'].includes(value.type)) put({ e: 'info', t: t(), ep: value.topologyEpoch ?? value.epoch ?? 0, stages: value.resizeStages, audio: value.audio, w: value.sourceWidth, h: value.sourceHeight }); else if (/^stream\.(tracks\.)?(resizing|resize)/.test(value.type)) put({ e: value.type, t: t(), ep: value.topologyEpoch ?? value.epoch, reason: value.reason }); else if (value.type === 'stream.stats' && value.udpPath !== undefined) put({ e: 'path', t: t(), udp: value.udpPath }); return told(value); };
  stream.media = data => { came('w', data); return media(data); };
  if (stream.app) stream.app.stream = Object.create(stream, { media: { value: data => { came('u', data); return media(data); } } });
  return { put: v => put({ t: t(), ...v }), firsts, end: () => new Promise(done => to.end(done)) };
}
function play(name, seconds) {
  const log = `tone-${name}.jsonl`, child = spawn(process.env.SOUND_EXE, ['tone', file(log), String(seconds), String(seconds + 15)], { stdio: 'ignore', windowsHide: true, env: { ...process.env, TONE_SWEEP: '1' } }), over = new Promise(done => child.on('exit', done));
  return { over, stop: () => child.kill(), plays: () => until('the program to play', 20_000, () => lines(log).some(r => r.event === 'plays')), rows: () => lines(log) };
}
// Beside the Host, and as its own thread: a program of its own that hears the output device.
function listen(name) { const stop = file(`listen-${name}.stop`); spawn(process.env.SOUND_EXE, ['listen', file(`listen-${name}.jsonl`), stop, 'plain'], { stdio: 'ignore', windowsHide: true }); return () => writeFileSync(stop, ''); }
const moving = async (stream, work) => { const picture = spawn('powershell.exe', ['-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', join(import.meta.dirname, 'screen.ps1'), '-Out', out], { stdio: 'ignore', windowsHide: true }); try { const from = stream.frames; await until('a moving picture', 30_000, () => stream.live() && stream.frames > from + 60); return await work(); } finally { picture.kill(); } };
// One change as the apps ask for it: refused ones again after half a second. Over with the first picture of the new size.
async function change(stream, log, width, height) {
  const before = stream.info; let asked = 0, id = '', again = 0; const ask = () => { asked = now(); id = `snd-${Math.round(asked)}-${again++}`; log.put({ e: 'ask', w: width, h: height, again }); stream.send({ type: 'stream.resize', requestId: id, monitor: '0', width, height, fps: 60 }); }, from = now(); ask();
  const info = await until('the new size', 30_000, () => { if (stream.refused?.requestId === id && stream.refused.unchanged === true && ['resize_in_progress', 'resize_rate_limited'].includes(stream.refused.reason) && now() - asked > 500) ask(); return stream.live() && stream.info !== before && stream.info.sourceWidth === width && stream.info.sourceHeight === height; }, 4);
  const epoch = stream.info.epoch, first = await until('a key frame of the new size', 20_000, () => stream.live() && log.firsts.get(`${epoch}/0`), 2);
  return { to: `${width}x${height}`, epoch, infoMs: info.ms, pictureMs: Math.round(first.value - from) };
}
async function changeBoth(stream, log, sizes) {
  const layout = stream.layout, requestId = `snd-${Math.round(now())}`, from = now(); log.put({ e: 'ask', w: sizes[0][0], h: sizes[0][1] });
  stream.send({ type: 'stream.tracks.resize', requestId, topologyEpoch: layout.topologyEpoch, fps: 60, tracks: sizes.map(([width, height], n) => ({ id: String(n), width, height, x: sizes.slice(0, n).reduce((sum, [w]) => sum + w, 0), y: 0 })) });
  const info = await until('the new sizes', 30_000, () => { if (stream.refused?.requestId === requestId) throw Error('refused: ' + JSON.stringify(stream.refused)); return stream.live() && stream.layout !== layout; }, 4); await until('both monitors', 20_000, () => stream.live() && stream.readied, 2);
  return { to: sizes.map(s => s.join('x')).join('+'), epoch: stream.layout.topologyEpoch, infoMs: info.ms, pictureMs: Math.round(now() - from) };
}
const SIZES = [[1600, 900], [1280, 720], [1366, 768], [1920, 1080], [1024, 768], [1440, 900]];
async function part(name, options, seconds, work) {
  const began = now(); let stream, log, tone, deaf;
  try {
    if (options.both) { await twoDisplays(); stream = await connectBoth([[1280, 720], [1024, 768]], { hear: true }); } else { await oneDisplay(); stream = await connect(1280, 720, { opus: true, app: true, ...options }); }
    log = trace(stream, name); if (seconds) { tone = play(name, seconds); await tone.plays(); deaf = listen(name); }
    const value = await moving(stream, async () => { await sleep(6000); return work(stream, log); }); log.put({ e: 'end' }); await sleep(500);
    console.log(`${name}: ${JSON.stringify({ ms: Math.round(now() - began), firstPictureMs: stream.firstPictureMs, audio: (stream.layout ?? stream.info)?.audio, udp: stream.app?.counts, changes: value })}`);
  } catch (error) { failed++; console.log(`${name}: FAILED ${error.message} ${JSON.stringify({ closed: stream?.closed, messages: stream?.messages?.slice(-8) })}`); }
  finally { deaf?.(); tone?.stop(); try { if (stream && !stream.closed) await stream.stop(); } catch { } await log?.end(); }
}
const spaced = (count, gap, sizes = SIZES) => async (stream, log) => { const all = []; for (let n = 0; n < count; n++) { const from = now(); all.push(await change(stream, log, ...sizes[n % sizes.length])); await sleep(Math.max(0, from + gap - now())); } return all; };
await signIn(); await part('warm', {}, 14, async () => { await sleep(6000); return []; });
if (parts.includes('one')) await part('one', {}, 180, spaced(24, 6000));
if (parts.includes('fast')) await part('fast', {}, 120, async (stream, log) => { const all = []; for (let round = 0; round < 6; round++) { for (let n = 0; n < 5; n++) all.push({ round, ...await change(stream, log, ...SIZES[(round * 5 + n) % SIZES.length]) }); await sleep(7000); } return all; });
if (parts.includes('wss')) await part('wss', { app: false }, 60, spaced(6, 5000));
if (parts.includes('pcm')) await part('pcm', { opus: false }, 60, spaced(6, 6000));
// The tone begins two seconds after the last of four changes in silence.
if (parts.includes('quiet')) await part('quiet', {}, 0, async (stream, log) => { const all = await spaced(4, 4000)(stream, log), tone = play('quiet-after', 6); await tone.plays(); log.put({ e: 'plays', at: tone.rows().find(r => r.event === 'plays').at - performance.timeOrigin }); await sleep(5000); tone.stop(); return all; });
if (parts.includes('both')) await part('both', { both: true }, 180, async (stream, log) => { const all = [], two = [[[1440, 900], [1280, 720]], [[2480, 720], [1024, 768]]]; for (let n = 0; n < 24; n++) { const from = now(); all.push(await changeBoth(stream, log, two[n % 2])); await sleep(Math.max(0, from + 6000 - now())); } return all; });
await signOut().catch(() => {}); console.log(failed ? `${failed} parts failed` : 'every part was measured'); process.exit(failed ? 1 : 0);
