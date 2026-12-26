// One connection from sign-in to sign-off, the way the apps make it, and what it saw (run.ps1 starts this).
//   node client.mjs <origin> <control> <out folder>
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { act, connect, connectBoth, desktop, displays, keepsLayout, now, oneDisplay, out, seen, signIn, signOut, sleep, state, twoDisplays, until } from './viewer.mjs';

const steps = []; let stream;
async function step(name, run) {
  const began = now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 600); }
  row.ms = Math.round(now() - began); console.log(`${(now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, 'client.json'), JSON.stringify({ steps, messages: stream?.messages, infos: stream?.infos, closed: stream?.closed }, null, 1)); return row.ok;
}
const size = () => seen().filter(v => v.event === 'size').at(-1);

await step('signIn', async () => { await signIn(); const { name, host } = await desktop(); return { name, streaming: host?.capabilities?.streaming, monitors: host?.capabilities?.monitors?.length }; });
await step('oneDisplay', oneDisplay);
let own; await step('ownDisplays', async () => own = await displays());
if (await step('connect', async () => { stream = await connect(1600, 900, { keep: 'first' }); const { width, height, sourceWidth, sourceHeight } = stream.info; return { firstPictureMs: stream.firstPictureMs, width, height, source: [sourceWidth, sourceHeight] }; })) {
  await step('moves', async () => { await stream.pictures(60, 30_000); await sleep(5000); return { ...stream.rate(5000), kbps: Math.round(stream.bytes * 8 / 1000 / ((stream.times.at(-1) - stream.times[0]) / 1000)), sound: stream.sound, desktop: size() }; });
  await step('input', () => stream.click());
  // Before the window above: the first window its worker cannot reach decides who injects for the rest of the stream.
  if (process.env.QUESTION) await step('question', () => stream.question(process.env.QUESTION));
  await step('above', () => stream.above());
  for (const [width, height] of [[1280, 800], [1920, 1080]]) await step(`size ${width}x${height}`, async () => ({ ...await stream.size(width, height, 'size'), desktop: size() }));
  await step('cut', async () => ({ pictureAfterMs: await stream.cut() }));
  await step('cutHost', () => stream.cutHost('lets go'));
  await step('cutHostDrag', () => stream.cutHost('keeps'));
  // Windows lays the displays out anew by itself, four ways; then the line breaks once, so that whole pictures of the layout that was put back are kept.
  if (keepsLayout()) {
    for (const how of ['extend', 'internal', 'external', 'clone']) await step(`laidOut ${how}`, async () => { const v = await stream.laidOut(how); if (how === 'extend' && !v.changed) throw Error('Windows changed nothing: ' + JSON.stringify(v)); return v; });
    await step('laidOut pictures', async () => { const { sourceWidth, sourceHeight } = stream.info; stream.keep('laid', sourceWidth, sourceHeight, 60); return { size: [sourceWidth, sourceHeight], pictureAfterMs: await stream.cut() }; });
  }
  await step('restart', async () => { const v = await stream.restart(); if (v.server.streams !== 1) throw Error('the server handed no stream over: ' + JSON.stringify(v)); return { ...v, after: await stream.click() }; });
  await step('minute', async () => { await sleep(60_000); stream.live(); return { ...stream.rate(60_000), frames: stream.frames, keys: stream.keys }; });
  await step('end', async () => { const closed = await stream.stop(); await sleep(6000); return { closed, desktop: size(), sessions: (await state()).sessions.length }; });
  if (keepsLayout()) for (const wait of [0, 150, 600]) await step(`laidOut end ${wait}`, async () => { await oneDisplay(); stream = await connect(1600, 900, { audio: false }); await stream.pictures(20, 15_000); return stream.endLaidOut('extend', wait, own); });
  await step('again', async () => { await oneDisplay(); stream = await connect(1600, 900, { audio: false }); await stream.pictures(30, 15_000); const ms = stream.firstPictureMs; await stream.stop(); return { firstPictureMs: ms }; });
}
// Two monitors, each in a window of its own: the pictures of both, every kind of break, new sizes, and one monitor again.
await step('twoDisplays', twoDisplays);
let both;
if (await step('bothConnect', async () => { both = await connectBoth([[1600, 900], [1280, 800]]); return { firstPictureMs: both.firstPictureMs, tracks: both.layout.tracks.map(t => `${t.id} ${t.width}x${t.height} at ${t.left},${t.top}`) }; })) {
  await step('bothMove', async () => { await sleep(5000); both.live(); return { ...both.counts(), sound: both.sound, cursors: both.cursors, desktop: size() }; });
  await step('bothInput', () => both.click());
  await step('bothAbove', () => both.above());
  await step('bothCut', async () => { const { resume } = both, from = now(); if (!resume) throw Error('no resume token'); await act('cut'); await until('the socket to end', 5000, () => both.closed); both.closed = null; const keys = both.both(20_000); await both.open(); await keys; return { keysAfterMs: Math.round(now() - from) }; });
  if (keepsLayout()) await step('bothLaidOut', async () => { const v = await both.laidOut('extend'); if (!v.changed) throw Error('Windows changed nothing: ' + JSON.stringify(v)); if (!both.resume) throw Error('no resume token'); await act('cut'); await until('the socket to end', 5000, () => both.closed); both.closed = null; const keys = both.both(20_000); await both.open(); await keys; return { ...v, after: both.counts() }; });
  await step('bothCutHost', async () => { const held = await both.hold(), was = both.resumed ?? 0, from = now(), keys = both.both(40_000); await act('cut-host'); await act('cut-tracks'); held.letGo(); await until('session.resumed', 40_000, () => both.live() && (both.resumed ?? 0) > was); const resumedMs = Math.round(now() - from); await keys; const keysAfterMs = Math.round(now() - from); return { resumedMs, keysAfterMs, upMs: await held.up() }; });
  await step('bothSizes', () => both.sizes([[1280, 800], [1600, 900]]));
  await step('bothAfter', async () => { await sleep(12_000); both.live(); return both.counts(); });
  await step('bothEnd', async () => { const closed = await both.stop(); await sleep(6000); return { closed, desktop: size(), sessions: (await state()).sessions.length }; });
}
await step('oneAgain', async () => { const one = await oneDisplay(); stream = await connect(1600, 900, { audio: false }); await stream.pictures(30, 15_000); const ms = stream.firstPictureMs; await stream.stop(); return { ...one, firstPictureMs: ms }; });
await step('signOut', signOut);
process.exit(steps.every(s => s.ok) ? 0 : 1);
