// One connection from sign-in to sign-off, the way the apps make it, and what it saw (run.ps1 starts this).
//   node client.mjs <origin> <control> <out folder>
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, desktop, now, oneDisplay, out, seen, signIn, signOut, sleep, state, until } from './viewer.mjs';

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
if (await step('connect', async () => { stream = await connect(1600, 900, { keep: 'first' }); const { width, height, sourceWidth, sourceHeight } = stream.info; return { firstPictureMs: stream.firstPictureMs, width, height, source: [sourceWidth, sourceHeight] }; })) {
  await step('moves', async () => { await stream.pictures(60, 30_000); await sleep(5000); return { ...stream.rate(5000), kbps: Math.round(stream.bytes * 8 / 1000 / ((stream.times.at(-1) - stream.times[0]) / 1000)), sound: stream.sound, desktop: size() }; });
  await step('input', () => stream.click());
  for (const [width, height] of [[1280, 800], [1920, 1080]]) await step(`size ${width}x${height}`, async () => ({ ...await stream.size(width, height, 'size'), desktop: size() }));
  await step('cut', async () => ({ pictureAfterMs: await stream.cut() }));
  await step('cutHost', async () => ({ resumedAfterMs: await stream.cutHost() }));
  await step('minute', async () => { await sleep(60_000); stream.live(); return { ...stream.rate(60_000), frames: stream.frames, keys: stream.keys }; });
  await step('end', async () => { const closed = await stream.stop(); await sleep(6000); return { closed, desktop: size(), sessions: (await state()).sessions.length }; });
  await step('again', async () => { await oneDisplay(); stream = await connect(1600, 900, { audio: false }); await stream.pictures(30, 15_000); const ms = stream.firstPictureMs; await stream.stop(); return { firstPictureMs: ms }; });
}
await step('signOut', signOut);
process.exit(steps.every(s => s.ok) ? 0 : 1);
