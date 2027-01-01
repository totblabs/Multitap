// The lock screen of a PC in the stream (lock-stream-v1), as the apps open it: this machine is an approved local PC of the real server
// (server.mjs, PROBE_PC), its Windows is locked (lock-screen.ps1), and this is the app (viewer.mjs, lock-view.mjs).
//   node lock-screen.mjs <origin> <control> <out folder> <how> <name>
// how, with commas: what to do once the picture is there.
//   ready            nothing is locked yet: one virtual monitor, as the apps ask for before they connect
//   under            the stream is opened first, and Windows is locked under it
//   key | click | tap   the clock goes away for the password
//   wrong            a wrong password first, which must not open anything
//   places | letters the password by the places of the keys, as a PC sends it, or by its characters, as a phone does
//   none             the account has no password: Enter alone
//   watch            only looks (with key: also at what comes after it), and leaves again while Windows stays locked
//   failed           the display cannot be prepared after the unlock: the desktop as it is, and sizes that have it tried again
//   refused          this Windows asks for Ctrl+Alt+Del: no stream is offered
// After an unlock the desktop has to be there in the same stream: its picture, a click and a key, another size, a sound where this machine has a
// sound device. LOCK_PASSWORD: the password. Writes lock-<name>.json, the pictures (*.h264) and the last one of each kind as PNG.
import { spawn } from 'node:child_process';
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { seen, connect, desktop, displays, now, oneDisplay, out, signIn, signOut, sleep, until } from './viewer.mjs';
import { click, count, hear, isLocked, lockWindows, look, move, open, report, said, seat, space, tap, words, wrong } from './lock-view.mjs';

const how = process.argv[5].split(','), name = process.argv[6] ?? how.join('-'), word = process.env.LOCK_PASSWORD ?? '', W = 1600, H = 900, does = what => how.includes(what);
const began = now(), ms = () => Math.round(now() - began), told = { name, how, steps: [] };
const say = (what, value) => { told.steps.push({ ms: ms(), what, value }); console.log(String(ms()).padStart(7), what, value === undefined ? '' : JSON.stringify(value)); writeFileSync(join(out, `lock-${name}.json`), JSON.stringify({ ...told, words: seat.stream?.locks, closed: seat.stream?.closed }, null, 1)); };
const first = does('click') ? () => click(0.5, 0.4) : does('tap') ? () => tap(0.5, 0.4) : space;
const keep = what => seat.stream.keep(`${name}-${what}`, W, H, 1e6), shown = (what, desk) => look(`${name}-${what}`, W, H, desk);
const offered = async () => { const d = await desktop(); return { canConnect: d.canConnect === true, locked: d.host?.capabilities?.windowsLocked === true, reason: d.host?.capabilities?.consoleRecoveryReason ?? null }; };

// The Host keeps the displays of before in a file, and without that it changes none. Nobody else can read or write it until the answer is called; it is gone then.
async function holdFile() {
  const run = spawn('powershell.exe', ['-NoProfile', '-Command', "$f = [IO.FileStream]::new('C:\\ProgramData\\Multitap\\Host\\private\\display-v2.state', 'OpenOrCreate', 'ReadWrite', 'None', 4096, 'DeleteOnClose'); 'held'; $null = [Console]::In.ReadLine(); $f.Dispose()"], { windowsHide: true }); let told = '', over = false;
  for (const from of [run.stdout, run.stderr]) from.on('data', text => { told += text; }); run.on('exit', () => { over = true; });
  await until('the file to be held', 30_000, () => { if (over) throw Error('the file is not held: ' + told); return told.includes('held'); }); return async () => { run.stdin.end(); await until('the file to be free', 10_000, () => over); };
}
// Another size, which is refused at once whatever becomes of the display; `tries`: and the display is tried again for it.
async function refusedSize(id, tries) {
  const from = count(), at = now(), { stream } = seat; stream.refused = null; stream.send({ type: 'stream.resize', requestId: id, monitor: '0', width: 1280, height: 800, fps: 60 });
  const { value } = await until('the refusal', 14_000, () => stream.live() && stream.refused?.requestId === id && stream.refused), told = { ms: Math.round(now() - at), reason: value.reason, words: words(from).map(v => v.state) };
  if (told.reason !== 'desktop_unavailable' || value.unchanged !== true || told.ms > 3000 || told.words.join() !== (tries ? 'unlocked' : '')) throw Error(JSON.stringify({ id, ...told })); return { from, told };
}

let bad = null;
try {
  await signIn();
  if (does('ready')) { if (await isLocked()) throw Error('locked before anything'); say('one display', await oneDisplay()); say('displays', await displays()); }
  else if (does('refused')) {
    // Nothing of the lock screen can be offered here, and the list and the connection both say no; not once in five seconds.
    for (let n = 0; n < 50; n++) { const v = await offered(); if (v.canConnect || v.locked) throw Error('offered: ' + JSON.stringify(v)); await sleep(100); }
    const answer = await connect(W, H, { lock: true }).then(() => 'a stream', error => String(error.message)); if (!/ 409 /.test(answer)) throw Error('not refused: ' + answer); say('refused', { ...await offered(), answer });
  } else {
    const begin = async what => { seat.stream = await connect(W, H, { keep: `${name}-${what}`, count: 1e6, touch: true, text: true, lock: true }); const { sourceWidth, sourceHeight } = seat.stream.info; say('first picture', { ms: seat.stream.firstPictureMs, size: [sourceWidth, sourceHeight], words: words().map(v => v.state) }); };
    if (does('under')) {
      await begin('first'); await seat.stream.pictures(20, 20_000); say('the desktop', { input: await seat.stream.click() });
      // From the word on not one picture of the desktop: the file begins with the key frame after it.
      seat.stream.onLock = state => { if (state === 'locked') keep('locked'); }; const at = now(); await lockWindows(); await said(0, 'locked', 20_000); say('locked under it', { ms: Math.round(now() - at) });
    } else {
      const offer = await until('the locked PC to be offered', 30_000, async () => { const v = await offered(); return v.canConnect && v.locked; }, 100); say('offered', { waitedMs: offer.ms });
      await begin('locked');
    }
    await until('a picture of the lock screen', 30_000, () => seat.stream.live() && seat.stream.file.ready); await sleep(4000); seat.stream.live(); if (!await isLocked()) throw Error('Windows is not locked any more');
    if (!does('under')) say('the lock screen', await shown('locked', false));
    if (does('watch')) {
      move(0.5, 0.5); await sleep(2000); if (does('key')) { const before = seat.stream.frames; await first(); const { ms: after } = await until('another picture', 8000, () => seat.stream.live() && seat.stream.frames > before); await sleep(3000); say('after the key', { afterMs: after, ...await shown('locked', false) }); }
      const ms = Number(process.env.LOCK_WATCH_MS ?? 0); if (ms) { say('looking', { ms }); await sleep(ms); seat.stream.live(); }
      if (words().some(v => v.state !== 'locked') || !await isLocked()) throw Error('opened by looking'); say('left', await seat.stream.stop());
    } else if (does('failed')) {
      const free = await holdFile(), { stream } = seat; let opening = null; stream.onLock = state => { if (state === 'unlocked' && !opening) { opening = true; keep('opening'); } if (state === 'display_failed' && opening === true) { opening = 'over'; keep('asitis'); } if (state === 'ready') keep('desk'); };
      const end = await open(0, first, word, !does('letters')).then(() => 'ready', error => String(error.message)); if (end !== 'display_failed') throw Error(`its display was to fail: ${end} ${JSON.stringify(words())}`);
      await stream.pictures(20, 20_000); const input = await stream.click(), display = seen().findLast(v => v.event === 'size'), wide = Math.min(W, H * display.width / display.height), high = Math.min(H, W * display.height / display.width);
      // Where the person sees it, with bars beside the display or above it: a quarter from the left and from below in the picture (viewer.mjs click).
      const place = [(0.25 * W - (W - wide) / 2) / wide * display.width, (0.75 * H - (H - high) / 2) / high * display.height]; if (Math.abs(input.click.x - place[0]) > 4 || Math.abs(input.click.y - place[1]) > 4) throw Error(`the click went elsewhere: ${JSON.stringify({ input, display, place })}`);
      say('as it is', { words: words().map(v => v.state), input, shown: await shown('asitis', true).catch(error => String(error.message)) });
      // The app asks for its size at once, by itself: refused, and nothing begins. Later one has it tried again, and the pictures go on from the refusal.
      await sleep(11_000); const vain = await refusedSize('in-vain', true); keep('again'); const went = stream.frames, { ms } = await until('a picture to begin with', 3000, () => stream.live() && stream.file.ready), failed = (await said(vain.from, 'display_failed', 60_000)).value;
      say('tried again in vain', { ...vain.told, pictureAfterMs: ms, tookMs: Math.round(failed.at - words(vain.from)[0].at), pictures: failed.frames - went }); say('a size right after it', (await refusedSize('at-once', false)).told); await stream.pictures(20, 20_000);
      await free(); await sleep(11_000); const then = await refusedSize('then', true), ready = (await said(then.from, 'ready', 60_000)).value; say('tried again', { ...then.told, tookMs: Math.round(ready.at - words(then.from)[0].at) });
      await stream.pictures(20, 20_000); await sleep(2500); say('the desktop', { size: [stream.info.sourceWidth, stream.info.sourceHeight], input: await stream.click(), locked: await shown('locked', false), desk: await shown('desk', true) });
      say('another size', { ...await stream.size(1280, 800), input: await stream.click() }); say('ended', await stream.stop());
    } else {
      if (does('wrong')) { await wrong(0, first, 'nope-1'); say('a wrong password', { words: words().map(v => v.state) }); }
      let unlocked = false; const back = seat.stream.onLock; seat.stream.onLock = state => { back?.(state); if (state === 'unlocked') { unlocked = true; keep('opening'); } if (state === 'ready') keep('desk'); };
      const opened = await open(0, does('wrong') ? async () => {} : first, does('none') ? null : word, !does('letters')); say('unlocked', { ...opened, words: words().map(v => v.state) });
      await seat.stream.pictures(20, 20_000); await sleep(2500); const { sourceWidth, sourceHeight } = seat.stream.info; if (sourceWidth !== W || sourceHeight !== H) throw Error(`the desktop is ${sourceWidth}x${sourceHeight}`);
      const heard = await hear(); if (heard !== null && heard < 20) throw Error(`${heard} pieces of a sound that played at the desktop`);
      say('the desktop', { input: await seat.stream.click(), sound: heard, locked: await shown('locked', false), desk: await shown('desk', true) });
      say('another size', { ...await seat.stream.size(1280, 800), input: await seat.stream.click() }); if (!unlocked || count() < 3) throw Error('words: ' + JSON.stringify(words()));
      say('ended', await seat.stream.stop());
    }
  }
  await signOut();
} catch (error) { bad = String(error.message ?? error).slice(0, 1200); say('FAILED', { why: bad, lock: await report().then(c => ({ reason: c.consoleRecoveryReason, locked: c.windowsLocked })).catch(() => null) }); await seat.stream?.stop().catch(() => {}); await signOut().catch(() => {}); }
process.exit(bad ? 1 : 0);
