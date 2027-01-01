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
//   refused          this Windows asks for Ctrl+Alt+Del: no stream is offered
// After an unlock the desktop has to be there in the same stream: its picture, a click and a key, another size, a sound where this machine has a
// sound device. LOCK_PASSWORD: the password. Writes lock-<name>.json, the pictures (*.h264) and the last one of each kind as PNG.
import { writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, desktop, displays, now, oneDisplay, out, signIn, signOut, sleep, until } from './viewer.mjs';
import { click, count, hear, isLocked, lockWindows, look, move, open, report, said, seat, space, tap, words, wrong } from './lock-view.mjs';

const how = process.argv[5].split(','), name = process.argv[6] ?? how.join('-'), word = process.env.LOCK_PASSWORD ?? '', W = 1600, H = 900, does = what => how.includes(what);
const began = now(), ms = () => Math.round(now() - began), told = { name, how, steps: [] };
const say = (what, value) => { told.steps.push({ ms: ms(), what, value }); console.log(String(ms()).padStart(7), what, value === undefined ? '' : JSON.stringify(value)); writeFileSync(join(out, `lock-${name}.json`), JSON.stringify({ ...told, words: seat.stream?.locks, closed: seat.stream?.closed }, null, 1)); };
const first = does('click') ? () => click(0.5, 0.4) : does('tap') ? () => tap(0.5, 0.4) : space;
const keep = what => seat.stream.keep(`${name}-${what}`, W, H, 1e6), shown = (what, desk) => look(`${name}-${what}`, W, H, desk);
const offered = async () => { const d = await desktop(); return { canConnect: d.canConnect === true, locked: d.host?.capabilities?.windowsLocked === true, reason: d.host?.capabilities?.consoleRecoveryReason ?? null }; };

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
