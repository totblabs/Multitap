// The lock screen in the stream (lock-stream-v1), from the connection to the end, on a real Windows 11 that a person without a password is signed in to
// (job-stream.ps1): this machine is an approved local PC of the real server (../windows-desktop-qa/server.mjs, PROBE_PC), and this is the app.
//   node lock-stream.mjs <origin> <control> <out folder> [parts]
// parts, with commas, all of them where none is named: hand (locked by LockWorkStation, steps 1 to 5), dark (the display off, nothing locked), itself (Windows
// locks by itself), password (an account with one), still (a stream nobody touches for 17 minutes), still-on (the same with the switch on), gone (the display is turned off under a stream).
// What it shares with the quick check on GitHub's own Windows Server is in ../windows-desktop-qa/lock-view.mjs. Each step is a row of lock-stream.json.
// The account gets a password for a while and loses it again, and Windows' display timeout is changed: never on a machine somebody uses.
import { spawnSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { connect, desktop, displays, layout, now, oneDisplay, out, signIn, signOut, sleep, state, until } from '../windows-desktop-qa/viewer.mjs';
import { click, count, enter, hear, isLocked, key, lock, lockWindows, look, move, open, ownAgain, powershell, report, rows, said, seat, space, tap, words, wrong } from '../windows-desktop-qa/lock-view.mjs';

const steps = []; let stream; const written = r => `${r.time.slice(11, 23)} ${JSON.stringify(r.values)}`;
const save = () => writeFileSync(join(out, 'lock-stream.json'), JSON.stringify({ steps, locks: stream?.locks, infos: stream?.infos, messages: stream?.messages, closed: stream?.closed }, null, 1));
async function step(name, run) {
  const began = now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 3000); row.beside = beside(12); row.rows = await rows().then(all => all.slice(-10).map(written)).catch(() => null); }
  row.ms = Math.round(now() - began); console.log(`${(now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`); for (const line of [...(row.beside ?? []), ...(row.rows ?? [])]) console.log('       ', line); save(); return row.ok;
}
const size = () => ({ sent: [stream.info.width, stream.info.height], source: [stream.info.sourceWidth, stream.info.sourceHeight], epoch: stream.info.epoch });
// From now on the pictures go to another file, beginning with the next key frame.
const keep = (what, width, height) => stream.keep(what, width, height, 1e6);

const restart = () => powershell('Restart-Service MultitapHost -Force');
const display = minutes => powershell(`powercfg.exe /change monitor-timeout-ac ${minutes}`);
// One JSON request on the Host program's standard input, as Host settings makes it.
const host = request => { const r = spawnSync(`${process.env.ProgramFiles}\\Multitap\\Host\\bin\\MultitapHost.exe`, ['--settings-rpc-stdin'], { input: JSON.stringify(request), env: { ...process.env, MULTITAP_LANG: 'en' }, windowsHide: true }); if (r.error || r.status !== 0) throw Error(`${request.action}: ${r.error ?? String(r.stdout).slice(0, 300)}`); return JSON.parse(String(r.stdout)); };
// What the Host wrote down of a start at the open desktop: the clock lay over it, or the display was off and no clock came with it.
const clocks = async () => (await rows()).filter(r => r.values.stage === 266 && [9, 10].includes(r.values.error)).map(r => r.values.error === 10 ? { clock: false } : { keys: r.values.items, ok: r.values.ok });
// The Host tells its rows now and then: 4 s after the end was too soon (run 53085966840).
const newClocks = async before => { await until('the row', 40_000, async () => (await clocks()).length > before, 500).catch(() => 0); await sleep(1000); return (await clocks()).slice(before); };
// Connects, and everything of lock-view.mjs goes through this stream from now on. What a failed step left open is ended first: the PC has one viewer.
const begin = async (...a) => { if (stream && !stream.closed) await stream.stop().catch(() => 0); return stream = seat.stream = await connect(...a); };
const part = name => !process.argv[5] || process.argv[5].split(',').includes(name);
// The test picture never stands still, and one that does is sent again up to four times a second. Where it seems to, what brings it is said: the display may be off, or something lies over the desktop.
const moving = async () => {
  try { await stream.pictures(60, 10_000); } catch (error) {
    const saw = beside(8), told = [], more = how => stream.pictures(60, 6000).then(() => how, () => null); stream.live();
    move(0.5, 0.5); move(0.52, 0.5); told.push(await more('the mouse')); if (!told[0]) { await key(17, 29); told.push(await more('Ctrl')); }
    throw Error(`${error.message}; what brought them: ${told.filter(Boolean)[0] ?? 'neither the mouse nor Ctrl'}; before that ${saw.join(' // ')}`);
  }
};
// Each file ends with the word that ends what it is about.
const follow = files => { stream.onLock = word => { const next = files[word]; if (next) keep(next, 1600, 900); }; };
// Comes to a locked PC, opens it, and the desktop has to be there.
const back = async (what, limit, way = () => open(0, space)) => { let last; await until('the PC to be offered', limit, async () => { last = await desktop(); return last.canConnect === true; }, 300).catch(error => { throw Error(`${error.message} ${JSON.stringify({ online: last?.online, reason: last?.host?.capabilities?.consoleRecoveryReason })}`); }); await begin(1600, 900, { touch: true, text: true, lock: true, keep: what, count: 1e6 }); follow({ unlocked: `opening-${what}`, ready: `after-${what}` }); const first = stream.firstPictureMs, v = await way(); await stream.pictures(20, 20_000); await sleep(2500); return { firstPictureMs: first, ...v, ...size(), input: await stream.click(), locked: await look(what, 1600, 900, false), after: await look(`after-${what}`, 1600, 900, true) }; };
// What a program of SYSTEM saw last (job-stream.ps1, "beside"): the lock, the display, the desktop that has the input, and what is in front.
const beside = (lines = 6) => { try { return readFileSync(join(out, '..', 'beside-steps.log'), 'utf8').trim().split(/\r?\n/).slice(-lines).map(l => l.slice(0, 260)); } catch (error) { return [String(error.message)]; } };
await step('signIn', async () => { await signIn(); const d = await desktop(); return { kind: d.kind, name: d.name, monitors: d.host?.capabilities?.monitors?.length }; });
let own; await step('before', async () => { await oneDisplay(); own = (await layout('read'))[0]; return own.displays; });
// 1. Windows is locked, and a stream is opened.
if (part('hand')) {
await step('lock', async () => { const ms = await lock(); await sleep(6000); const d = await desktop(); if (d.canConnect !== true) throw Error(JSON.stringify({ ms, canConnect: d.canConnect, reason: (await report()).consoleRecoveryReason, windowsLocked: (await report()).windowsLocked })); return { saidAfterMs: ms }; });
if (await step('connect locked', async () => { await begin(1600, 900, { keep: 'locked', count: 1e6, touch: true, lock: true }); const { sourceWidth, sourceHeight } = stream.info; if (sourceWidth !== 1600 || sourceHeight !== 900) throw Error('not the size asked for: ' + JSON.stringify(size())); return { firstPictureMs: stream.firstPictureMs, ...size(), words: words().map(v => v.state) }; })) {
  await step('stays locked', async () => { const from = stream.frames; await sleep(5000); stream.live(); if (!await isLocked() || words().some(v => v.state !== 'locked')) throw Error('not locked: ' + JSON.stringify(words())); const heard = await hear(); if (stream.sound) throw Error(`${stream.sound} pieces of sound from a locked Windows`); return { pictures: stream.frames - from, playedMeanwhile: heard !== null }; });
  await step('a size while locked', async () => { stream.refused = null; stream.send({ type: 'stream.resize', requestId: 'early', monitor: '0', width: 1280, height: 800, fps: 60 }); const { value } = await until('the refusal', 5000, () => stream.live() && stream.refused); if (value.reason !== 'desktop_unavailable' || value.unchanged !== true) throw Error(JSON.stringify(value)); return value.reason; });
  follow({ unlocked: 'opening', ready: 'desk' });
  const opened = await step('open it', async () => ({ ...await open(0, space), ...size(), soundBefore: stream.sound }));
  await step('the lock screen was shown', () => look('locked', 1600, 900, false));
  if (opened) {
    await step('the desktop', async () => { await stream.pictures(20, 20_000); await sleep(3000); const now_ = size(); if (now_.source.join() !== '1600,900') throw Error(JSON.stringify(now_)); const heard = await hear(); if (heard !== null && heard < 20) throw Error(`${heard} pieces of a sound that played at the desktop`); return { ...now_, displays: await displays(), input: await stream.click(), sound: heard }; });
    await step('its pictures', () => look('desk', 1600, 900, true));
    await step('another size', async () => { const v = await stream.size(1280, 800), again = await stream.size(1600, 900); return { first: v, again, input: await stream.click() }; });
  }
  // 2. Windows is locked under the stream: the second time with a tap, the third with the mouse.
  const ways = [['key', space], ['tap', () => tap(0.5, 0.4)], ['mouse', () => click(0.5, 0.4)]];
  for (const [name, first] of ways) await step(`locked under it, opened with the ${name}`, async () => {
    const from = count(), frames = stream.frames; await sleep(1500); follow({ locked: `under-${name}`, unlocked: `opening-${name}`, ready: `after-${name}` });
    const began = now(); await lockWindows(); const at = (await said(from, 'locked', 20_000)).value; await until('a picture of the lock screen', 20_000, () => stream.live() && stream.frames > at.frames + 2); await sleep(7000); stream.live();
    const v = await open(from, first); await stream.pictures(20, 20_000); await sleep(2500);
    return { lockedAfterMs: Math.round(at.at - began), pictures: stream.frames - frames, ...v, words: words(from).map(w => w.state), input: await stream.click(), locked: await look(`under-${name}`, 1600, 900, false), after: await look(`after-${name}`, 1600, 900, true) };
  });
  // 3. One after the other, without waiting for what comes of it.
  await step('locked and opened in a row', async () => { const from = count(); stream.onLock = null; for (let n = 0; n < 2; n++) { const mine = count(); await lockWindows(); await said(mine, 'locked', 20_000); await open(mine, space); } await stream.pictures(20, 20_000); return { words: words(from).map(w => w.state), input: await stream.click() }; });
  // The stream ends at the desktop: this PC has its own size again (ownAgain). A start of the service makes the monitor anew, so it is asked before those below.
  await step('ended at the desktop', async () => { const closed = await stream.stop(); await sleep(8000); const [left] = await layout('read'); await begin(1600, 900, { touch: true, lock: true }); return { closed, ...ownAgain(own, left) }; });
  // 4. The viewer leaves a locked PC, comes back to it, and the Host's service was started anew meanwhile.
  await step('left while locked', async () => { const from = count(); await lockWindows(); await said(from, 'locked', 20_000); await sleep(4000); const closed = await stream.stop(); await sleep(8000); if (!await isLocked()) throw Error('it is not locked any more'); return { closed }; });
  await step('back to it', () => back('back', 30_000));
  await step('the service starts anew while it is locked', async () => { await stream.stop(); await sleep(6000); await lock(); await restart(); await sleep(3000); const anew = await displays(); return { anew, ...await back('service', 90_000) }; });
  // The same under an open stream: whatever becomes of that one, the PC is not shut afterwards.
  await step('the service starts anew under the lock screen', async () => {
    const from = count(); await lockWindows(); await said(from, 'locked', 20_000); await sleep(3000); const was = stream.resumed ?? 0, frames = stream.frames; await restart();
    await until('the end of the stream, or its return', 120_000, () => stream.closed || ((stream.resumed ?? 0) > was && stream.frames > frames)); const ended = stream.closed ?? null;
    if (ended) return { ended, ...await back('under-service', 90_000) };
    const v = await open(from, space); await stream.pictures(20, 20_000); return { ended, ...v, input: await stream.click() };
  });
  await step('end', async () => { const closed = await stream.stop(); await sleep(8000); return { closed, left: await displays(), sessions: (await state()).sessions.length }; });
  // 5. An app that does not know of it can still see the lock screen and open it.
  await step('an app of before', async () => { await lock(); await begin(1600, 900, { keep: 'older', count: 1e6 }); await sleep(3000); for (let n = 0; n < 6 && await isLocked(); n++) { await space(); await sleep(3500); if (await isLocked()) { await enter(); await sleep(4000); } } if (await isLocked()) throw Error('it stays locked'); await sleep(8000); const input = await stream.click(); if (count()) throw Error('it was told something it does not know'); await stream.stop(); return { input }; });
}
}
if (part('dark')) {
  // 6. Nothing is locked, but the display went off a moment ago, and this machine has laid its clock over the open desktop. The Host's row says that it was
  // there: without it this step has shown nothing.
  await step('the clock over an open desktop', async () => {
    const before = (await clocks()).length; await display(1);
    try {
      await sleep(110_000); if (await isLocked()) throw Error('Windows is locked already');
      console.log('        before:', beside(3).join(' // ')); await begin(1600, 900, { keep: 'clock', count: 1e6, touch: true, lock: true }); await moving(); await sleep(4000); const input = await stream.click(), firstPictureMs = stream.firstPictureMs, told = count(); await stream.stop();
      const found = await newClocks(before), shown = await look('clock', 1600, 900, true); if (told) throw Error('it was told of a lock: ' + JSON.stringify(words()));
      if (found.length !== 1 || !found[0].keys || !found[0].ok) throw Error(JSON.stringify({ clock: found, shown })); return { firstPictureMs, clock: found[0], input, shown };
    } finally { await display(0); }
  });
  // 7. With "Don't lock automatically" on no clock comes and nothing is locked: the same start turns the display on and presses nothing (the row without a clock), says nothing, and its pictures come.
  await step("the display off, with \"Don't lock automatically\" on", async () => {
    const before = (await clocks()).length, on = host({ action: 'setKeepUnlocked', enabled: true }); await display(1);
    try {
      await sleep(110_000); if (await isLocked()) throw Error('Windows is locked');
      console.log('        before:', beside(3).join(' // ')); await begin(1600, 900, { keep: 'switch', count: 1e6, touch: true, lock: true }); await moving(); await sleep(3000); const input = await stream.click(), firstPictureMs = stream.firstPictureMs, told = count(); await stream.stop();
      const found = await newClocks(before); if (told || found.length !== 1 || found[0].clock !== false) throw Error(JSON.stringify({ words: words(), clock: found })); return { switch: on.keepUnlocked?.state, firstPictureMs, input, shown: await look('switch', 1600, 900, true) };
    } finally { await display(0); host({ action: 'setKeepUnlocked', enabled: false }); }
  });
}
// 8. Windows locks by itself, as it does on such a PC: its display goes off, and 15 minutes later (DelayLockInterval, as Windows itself set it) it is locked.
if (part('itself')) await step('Windows locked itself', async () => {
  const delay = await powershell("(Get-ItemProperty 'HKCU:\\Control Panel\\Desktop').DelayLockInterval"); await display(1);
  try { const { ms } = await until('Windows to lock itself', 25 * 60_000, isLocked, 1000); await sleep(20_000); return { delay, lockedAfterS: Math.round(ms / 1000), ...await back('itself', 30_000) }; } finally { await stream?.stop().catch(() => 0); await display(0); }
});
// 9. An account with a password: typed by the places of the keys after a wrong one, then under the stream by its characters, as the phone's keyboard gives them.
if (part('password')) {
  const word = 'Pv-lock7';
  await step('a password', async () => {
    await powershell(`Set-LocalUser -Name $env:USERNAME -Password (ConvertTo-SecureString '${word}' -AsPlainText -Force)`); await sleep(6000); await lock(); await sleep(4000);
    return back('password', 30_000, async () => { await wrong(0, space); return { wrongOpensNothing: true, ...await open(0, async () => {}, word) }; });
  });
  await step('a password by its characters, locked under the stream', async () => {
    const from = count(); follow({ locked: 'letters', unlocked: 'opening-letters', ready: 'after-letters' }); await lockWindows(); await said(from, 'locked', 20_000); await sleep(4000); const v = await open(from, () => click(0.5, 0.4), word, false); await stream.pictures(20, 20_000); await sleep(2500);
    const heard = await hear(); if (heard !== null && heard < 20) throw Error(`${heard} pieces of a sound that played at the desktop`); return { ...v, input: await stream.click(), sound: heard, locked: await look('letters', 1600, 900, false), after: await look('after-letters', 1600, 900, true) };
  });
  await step('the password is gone again', async () => { await stream?.stop().catch(() => 0); const text = await powershell(`& net.exe user $env:USERNAME '""'; $LASTEXITCODE`); if (!/0$/.test(text)) throw Error(text); });
}
// 10. Nobody touches the PC: its display went off, and may after every minute, and Windows would be locked 15 minutes after that. A stream begins, and nothing is
// sent in it. Its pictures come at once and go on, the display stays on, and nothing is locked: only the stream's own request can keep it so, the one movement
// at its start is long past. `dark`: how often Windows said that the display went off.
const dark = () => { try { return readFileSync(join(out, '..', 'beside-steps.log'), 'utf8').split(/\r?\n/).filter(l => /\* display = 0/.test(l)).length; } catch { return null; } };
for (const [name, on] of [['still', false], ['still-on', true]]) if (part(name)) await step(`a stream nobody touches${on ? ', with "Don\'t lock automatically" on' : ''}`, async () => {
  if (on) host({ action: 'setKeepUnlocked', enabled: true }); await display(1);
  try {
    await sleep(110_000); if (await isLocked()) throw Error('Windows is locked already'); const before = dark(); if (before === 0) throw Error('the display did not go off: this step shows nothing');
    console.log('        before:', beside(3).join(' // ')); await begin(1600, 900, { keep: name, count: 600, lock: true }); const firstPictureMs = stream.firstPictureMs, movingAfterMs = await stream.pictures(60, 10_000), perMinute = [];
    const requests = (await powershell('powercfg.exe /requests')).replace(/\s+/g, ' ').slice(0, 300);
    for (let n = 0; n < 17; n++) { const from = stream.frames; await sleep(60_000); stream.live(); perMinute.push(stream.frames - from); if (count() || await isLocked()) throw Error(`locked under it in minute ${n + 1}: ${JSON.stringify({ perMinute, words: words(), beside: beside(4) })}`); }
    const wentDark = before === null ? null : dark() - before, last = beside(1)[0]; if (wentDark) throw Error(`the display went off ${wentDark} times under the stream: ${beside(6).join(' // ')}`);
    if (Math.min(...perMinute) < 600) throw Error('the pictures stood still: ' + JSON.stringify(perMinute)); return { firstPictureMs, movingAfterMs, perMinute, wentDark, requests, last, input: await stream.click(), shown: await look(name, 1600, 900, true) };
  } finally { await stream?.stop().catch(() => 0); await display(0); if (on) host({ action: 'setKeepUnlocked', enabled: false }); }
});
// 11. The display is turned off under a stream all the same, as a program or a PC's own button can: no time-out does it, but nothing forbids it either. What the
// stream shows then, what brings its pictures back, and that Windows, when it locks itself 15 minutes later, comes into the picture and is opened there.
if (part('gone')) await step('the display is turned off under a stream', async () => {
  const off = async () => { const before = dark(); await powershell(`Add-Type -Name Off -Namespace Probe -MemberDefinition '[DllImport("user32")] public static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr first, IntPtr second, uint flags, uint ms, out IntPtr answer);'; $answer = [IntPtr]::Zero; $null = [Probe.Off]::SendMessageTimeout([IntPtr]0xffff, 0x112, [IntPtr]0xF170, [IntPtr]2, 2, 3000, [ref]$answer)`); await sleep(3000); if (before !== null && dark() === before) throw Error('the display did not go off: ' + beside(3).join(' // ')); };
  const pictures = async ms => { const from = stream.frames; await sleep(ms); stream.live(); return stream.frames - from; };
  await begin(1600, 900, { keep: 'gone', count: 300, touch: true, lock: true }); await moving(); const lit = await pictures(5000); await off(); const unlit = await pictures(5000); move(0.5, 0.5); await sleep(60); move(0.52, 0.5); const backAfterMs = await stream.pictures(60, 10_000);
  await off(); follow({ locked: 'gone-locked', unlocked: 'opening-gone', ready: 'after-gone' }); const from = count(), { ms } = await until('Windows to lock itself', 18 * 60_000, () => stream.live() && count() > from, 1000); if (!await isLocked()) throw Error('it was told of a lock that is none: ' + JSON.stringify(words(from)));
  await sleep(5000); const v = await open(from, space); await moving(); await sleep(2500);
  const told = { in5s: { lit, unlit }, backAfterMs, lockedAfterS: Math.round(ms / 1000), ...v, input: await stream.click(), locked: await look('gone-locked', 1600, 900, false), after: await look('after-gone', 1600, 900, true) }; await stream.stop(); return told;
});
await step('what the Host wrote down', async () => { await sleep(5000); const all = (await rows()).map(written); writeFileSync(join(out, 'lock-rows.txt'), all.join('\n') + '\n'); for (const row of all) console.log('  ', row); return all.length; });
await step('signOut', signOut);
process.exit(steps.every(s => s.ok) ? 0 : 1);
