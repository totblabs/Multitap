// Watches one stream while the Host is updated under it (run.ps1 -From): how long there was no picture, and whether the
// same connection went on or a new one was needed, as the apps make it after a Host came back.
//   node watch.mjs <origin> <control> <out folder>      writes watch-ready, ends when watch-end is there, then watch.json
import { existsSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, now, oneDisplay, out, signIn, signOut, sleep, until } from './viewer.mjs';

const file = name => join(out, name), result = { ok: false, connections: 1 }; for (const name of ['watch-ready', 'watch-end', 'watch.json']) rmSync(file(name), { force: true });
try {
  await signIn(); await oneDisplay(); let stream = await connect(1600, 900); await stream.pictures(60, 20_000); writeFileSync(file('watch-ready'), 'ready');
  let last = now(), frames = stream.frames; result.longestWithoutPictureMs = 0;
  const seenOne = () => { if (stream.frames !== frames) { const t = now(); result.longestWithoutPictureMs = Math.max(result.longestWithoutPictureMs, Math.round(t - last)); last = t; frames = stream.frames; } };
  while (!existsSync(file('watch-end'))) {
    await sleep(20); seenOne();
    if (stream.closed) {
      (result.ended ??= []).push({ ...stream.closed, resumings: stream.resumings ?? 0 });
      stream = (await until('a new connection', 120_000, async () => { try { await oneDisplay(); return await connect(1600, 900); } catch (error) { result.lastError = String(error.message ?? error).slice(0, 200); return null; } }, 500)).value;
      result.connections++; frames = -1; seenOne();
    }
  }
  await stream.pictures(60, 20_000); result.resumed = stream.resumed ?? 0; await stream.stop(); await signOut(); result.ok = true;
} catch (error) { result.error = String(error.message ?? error).slice(0, 500); }
writeFileSync(file('watch.json'), JSON.stringify(result)); process.exit(result.ok ? 0 : 1);
