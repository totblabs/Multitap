// The pen's side button in real programs at a real desktop (run.ps1 -Browsers): Naver Whale, Microsoft Edge, Chrome, Firefox, and Notepad.
// Each makes something else of such a drag, which is a drag with the right button to it: Whale its mouse gestures (Back, Forward, the page's
// ends), Edge a selection and its menu at the lift, its address bar only the menu. The Host gives it to all of them as the
// left button's (pen-button-drag-v1), so that it selects and nothing else happens; a tap with the button stays a right click and a drag without
// it scrolls. Twice: as the Host's own worker gives it to Windows, and through its SYSTEM helper (the mouse held).
//   node browser.mjs <origin> <control> <out folder> <program.exe>   (BROWSER_ROUNDS: how many more drags each way gets, 6 without it)
// Up to 12-31 this asked only whether something was selected: Edge passed with its menu open after every drag, and its address bar was never tried.
// The page says by itself what it got (only the browser asked for is listened to: Whale's program that was started ends and leaves another one
// running, which spoke for Edge in run 52896586359): it is served from here, has one page before it and one after it, and a drag that went back or
// forward shows by the page that speaks.
import { createServer } from 'node:http';
import { spawn, execFile, execFileSync } from 'node:child_process';
import { mkdtempSync, writeFileSync } from 'node:fs';
import { promisify } from 'node:util';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';
import { connect, oneDisplay, out, signIn, signOut, sleep, state, until } from './viewer.mjs';

const browser = process.argv[5], program = basename(browser, '.exe').toLowerCase(), mine = { whale: 'Whale/', msedge: 'Edg/', chrome: 'Chrome/', firefox: 'Firefox/' }[program], steps = []; let stream, page = null, heard = 0;
const rounds = Number(process.env.BROWSER_ROUNDS || 6);
async function step(name, run) {
  const began = performance.now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 6000); }
  row.ms = Math.round(performance.now() - began); console.log(`${(performance.now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, `browser-${program}.json`), JSON.stringify({ browser, steps, closed: stream?.closed }, null, 1)); return row.ok;
}
const next = { a: 'b', b: 'c', c: 'a' };
// The link stands lower than the bars a browser over the whole screen lets down when the mouse comes to the top (a click at 40 px met those, 12-31).
const link = 230, html = name => `<!doctype html><meta charset="utf-8"><title>${name}</title><body style="margin:0;font:22px sans-serif;white-space:nowrap"><a href="/${next[name]}" style="display:block;margin-top:${link - 45}px;height:90px;background:#dde">next</a>${
  Array.from({ length: 200 }, (_, n) => `<p>line ${n} the quick brown fox jumps over the lazy dog and runs away over the hills and far away again and again</p>`).join('')}<script>
const seen = []; for (const n of ['pointerdown', 'pointerup', 'pointercancel', 'contextmenu', 'dblclick']) addEventListener(n, e => seen.push(n + ' ' + (e.pointerType || '') + ' ' + e.button), true);
// All it heard of the last drag, in ms, moves of one kind counted together: what a failed one lacks.
// slow: what it got more than 0.1 s after Windows gave it: [page time, how late].
const slow = []; let log = []; const put = (n, e) => { const now = Math.round(performance.now()), late = Math.round(now - e.timeStamp); if (e.timeStamp > 0 && late > 100) { slow.push([now, late]); if (slow.length > 40) slow.shift(); } const last = log.at(-1), t = Math.round(performance.now()), at = 'clientX' in e ? ' ' + Math.round(e.clientX) + ',' + Math.round(e.clientY) : ''; if (last && last.n === n && n.endsWith('move')) { last.count++; last.to = t + at; } else log.push({ n, t: t + at, count: 1 }); log = log.slice(-24); };
for (const n of ['pointerdown', 'pointermove', 'pointerup', 'pointercancel', 'mousedown', 'mousemove', 'mouseup', 'selectstart', 'dragstart', 'blur', 'focus']) addEventListener(n, e => put(n.startsWith('pointer') ? e.pointerType + ' ' + n.slice(7) : n, e), true);
setInterval(() => fetch('/state', { method: 'POST', body: JSON.stringify({ page: '${name}', selected: String(getSelection()).length, y: Math.round(scrollY), inner: [innerWidth, innerHeight], screen: [screen.width, screen.height], ratio: devicePixelRatio, focus: document.hasFocus(), now: Math.round(performance.now()), slow, agent: navigator.userAgent, log, seen: seen.slice(-12), events: seen.length }) }).catch(() => {}), 60);
</script></body>`;
const server = createServer((q, r) => {
  if (q.method === 'POST') { let text = ''; q.on('data', d => { text += d; }); q.on('end', () => { try { const said = JSON.parse(text); if (!mine || said.agent.includes(mine) && !(program === 'chrome' && /Edg\/|Whale\//.test(said.agent))) { page = said; heard++; } } catch { /* cut off by a page that went away */ } r.end(); }); return; }
  const name = q.url.slice(1, 2); if (!next[name]) { r.statusCode = 404; r.end(); return; } r.setHeader('content-type', 'text/html; charset=utf-8'); r.setHeader('cache-control', 'no-store'); r.end(html(name));
}).listen(8186, '127.0.0.1');
const good = (value, ...tests) => { if (!tests.every(Boolean)) throw Error(JSON.stringify({ failed: tests.map((t, n) => t ? null : n).filter(n => n !== null), ...value })); return value; };

let W = 0, H = 0, child = null;
// The mouse and the keys say for which picture they are meant (stream.at); without it the Host passes them over once the size has changed.
const at = (x, y) => ({ x: x / (W - 1), y: y / (H - 1) }), here = (x, y) => stream.at(x / (W - 1), y / (H - 1)), say = m => stream.send({ type: 'input', ...m });
const pen = (phase, x, y, extra = {}) => say({ event: 'pen', phase, ...at(x, y), ...extra });
const click = async (x, y) => { say({ event: 'move', ...here(x, y) }); await sleep(60); for (const down of [true, false]) { say({ event: 'button', button: 'left', down, ...here(x, y) }); await sleep(50); } };
// Windows' numbers of the keys: the virtual key, the scan code, whether it is one of the extended ones.
const alt = [0x12, 0x38, false], back = [0x25, 0x4B, true], forward = [0x27, 0x4D, true], home = [0x24, 0x47, true], escape = [0x1B, 0x01, false], ctrl = [0x11, 0x1D, false], letterC = [0x43, 0x2E, false], letterL = [0x4C, 0x26, false], end = [0x23, 0x4F, true], f11 = [0x7A, 0x57, false];
const key = async (...keys) => { const tell = down => ([vk, scan, extended]) => say({ event: 'key', vk, scan, down, extended, ...stream.at() }); keys.forEach(tell(true)); await sleep(40); keys.reverse().forEach(tell(false)); };
// What the page says from now on, not what it said before.
const now = async () => { const from = heard; await until('the page', 8000, () => heard > from + 2, 30); return page; };
const on = (name, ms = 8000) => until('page ' + name, ms, async () => (await now()).page === name, 60).catch(error => { throw Error(error.message + ': ' + JSON.stringify(page)); });
async function stroke(x0, y0, x1, y1, extra, of = 30) {
  pen('hover', x0, y0, extra); await sleep(60); pen('down', x0, y0, { pressure: 0.5, ...extra }); await sleep(20);
  for (let n = 1; n <= of; n++) { pen('move', x0 + (x1 - x0) * n / of, y0 + (y1 - y0) * n / of, { pressure: 0.5, ...extra }); await sleep(12); }
  pen('up', x1, y1, extra); await sleep(40); pen('out', x1, y1); await sleep(1200);
}
// What the page heard since then, and that no menu came: a drag that also opens one is not what a hand expects of it.
const since = (v, was) => v.events > was.events ? v.seen.slice(-(v.events - was.events)) : [], quiet = heard => !heard.some(s => s.startsWith('contextmenu') || / 2$/.test(s));
// Windows' own word (UI Automation, the clipboard) about what no page can say: where the field with the keyboard is, what was copied.
const shell = async text => (await promisify(execFile)('powershell.exe', ['-NoProfile', '-Command', text], { windowsHide: true, timeout: 30_000 })).stdout.trim();
const uia = "$ErrorActionPreference='Stop'; Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes; Add-Type -Name D -Namespace N -MemberDefinition '[DllImport(\"user32.dll\")] public static extern bool SetProcessDPIAware();'; [void][N.D]::SetProcessDPIAware(); $A=[Windows.Automation.AutomationElement]; ";
const told = "; $r=$e.Current.BoundingRectangle; @{ name=\"$($e.Current.Name)\"; kind=\"$($e.Current.ControlType.ProgrammaticName)\"; class=\"$($e.Current.ClassName)\"; at=@([int]$r.Left,[int]$r.Top,[int]$r.Right,[int]$r.Bottom) } | ConvertTo-Json -Compress";
const focused = async () => JSON.parse(await shell(uia + '$e=$A::FocusedElement' + told));
// The text the keyboard's Copy takes now; nothing selected, or a menu in the way, leaves the word that was there.
const copied = async () => { await shell("Set-Clipboard 'nothing was copied'"); await sleep(300); await key(ctrl, letterC); await sleep(600); return shell('Get-Clipboard -Raw'); };
// Whether a menu of Windows' own is open.
const menu = async () => (await shell("Add-Type -Name M -Namespace N -MemberDefinition '[DllImport(\"user32.dll\", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, string t); [DllImport(\"user32.dll\")] public static extern bool IsWindowVisible(IntPtr w);'; [N.M]::IsWindowVisible([N.M]::FindWindowW('#32768', [NullString]::Value))")) === 'True';
// Page b, at its top, with nothing selected and no menu open.
async function begin() {
  await key(escape); for (let n = 0; n < 3 && (await now()).page !== 'b'; n++) { await key(alt, page.page === 'a' ? forward : back); await sleep(900); }
  // (Firefox glides to the top, and was 3 to 5 lines short of it after 0.4 s, 12-31.)
  await key(home); await click(W - 60, H - 60); await sleep(400); let v = await now(); for (let n = 1; (v.page !== 'b' || v.selected || v.y) && n < 25; n++, v = await now()) { if (n % 8 === 0 && v.y) await key(home); await sleep(200); }
  if (v.page !== 'b' || v.selected || v.y) throw Error('not at the beginning: ' + JSON.stringify(v)); return v;
}
async function strokes(name) {
  const y = Math.round(H * 0.5);
  for (const [way, x0, x1] of [['right', 200, 620], ['left', 620, 200]]) await step(`${name}: a drag to the ${way} with the side button selects`, async () => {
    const was = await begin(); await stroke(x0, y, x1, y, { barrel: true }); const v = await now(), heard = since(v, was); return good({ page: v.page, selected: v.selected, y: v.y, heard }, v.page === 'b', v.selected > 8, v.y === 0, quiet(heard));
  });
  await step(`${name}: a drag down with the side button selects lines`, async () => { const was = await begin(); await stroke(200, y - 100, 300, y + 160, { barrel: true }); const v = await now(), heard = since(v, was); return good({ page: v.page, selected: v.selected, y: v.y, heard }, v.page === 'b', v.selected > 100, v.y === 0, quiet(heard)); });
  // For half a second after a pen a browser passes over the mouse's moves and releases (12-31, tools/probes/pen/pen-then-mouse.ps1).
  await step(`${name}: a short drag with the side button right after a tap of the pen selects`, async () => {
    const was = await begin(); pen('hover', 900, y); await sleep(30); pen('down', 900, y, { pressure: 0.5 }); await sleep(40); pen('up', 900, y); await sleep(20); await stroke(200, y, 330, y, { barrel: true }, 8);
    const v = await now(), heard = since(v, was); return good({ page: v.page, selected: v.selected, y: v.y, heard }, v.page === 'b', v.selected > 4 && v.selected < 30, v.y === 0, quiet(heard));
  });
  // All of this drag's movements come within that half second, and the pen rests before it is lifted.
  await step(`${name}: the same with a rest before the lift selects`, async () => {
    const held = { barrel: true, pressure: 0.5 };
    const was = await begin(); pen('hover', 900, y); await sleep(30); pen('down', 900, y, { pressure: 0.5 }); await sleep(40); pen('up', 900, y); await sleep(20); pen('hover', 200, y, { barrel: true }); await sleep(40); pen('down', 200, y, held); await sleep(20);
    for (let n = 1; n <= 8; n++) { pen('move', 200 + 130 * n / 8, y, held); await sleep(12); } for (let n = 0; n < 12; n++) { pen('move', 330, y, held); await sleep(60); }
    pen('up', 330, y, { barrel: true }); await sleep(40); pen('out', 330, y); await sleep(1200); const v = await now(), heard = since(v, was); return good({ page: v.page, selected: v.selected, y: v.y, heard }, v.page === 'b', v.selected > 4 && v.selected < 30, v.y === 0, quiet(heard));
  });
  // Not a word selected by it: with a pen's two taps neither browser selects anything (12-31, run 52901441378).
  await step(`${name}: two taps are a double click`, async () => {
    await begin(); for (let n = 0; n < 2; n++) { for (let k = 0; k < 4; k++) { pen('hover', 400, y); await sleep(20); } pen('down', 400, y, { pressure: 0.5 }); await sleep(50); pen('up', 400, y); } await sleep(60); pen('out', 400, y); await sleep(1000);
    const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y, seen: v.seen }, v.page === 'b', v.seen.some(s => s.startsWith('dblclick')), v.y === 0);
  });
  await step(`${name}: a tap with the side button is a right click`, async () => {
    const was = await begin(); pen('hover', 400, y, { barrel: true }); await sleep(60); pen('down', 400, y, { barrel: true, pressure: 0.5 }); await sleep(40); pen('move', 403, y + 2, { barrel: true, pressure: 0.5 }); await sleep(40); pen('up', 403, y + 2, { barrel: true }); await sleep(60); pen('out', 403, y + 2); await sleep(800);
    // A page under an open menu may say nothing.
    await key(escape); const v = await now(), heard = since(v, was); return good({ page: v.page, selected: v.selected, heard }, v.page === 'b', heard.some(s => s.startsWith('contextmenu')), !heard.some(s => /pointerdown mouse/.test(s)));
  });
  await step(`${name}: a drag without the button scrolls`, async () => { await begin(); await stroke(400, y + 200, 400, y - 200, {}); const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y }, v.page === 'b', v.selected === 0, v.y > 100); });
  await step(`${name}: the address bar: a drag with the side button selects`, async () => {
    await begin(); await key(f11); await sleep(1500);
    try {
      await key(ctrl, letterL); await sleep(600); const field = await focused(), [l, t, r, b] = field.at, x = l + Math.min(Math.round((r - l) * 0.8), 520), y = Math.round((t + b) / 2);
      if (!(r - l > 250 && b - t > 8 && b - t < 80)) throw Error('no address bar: ' + JSON.stringify(field));
      // Ctrl+L has selected the address already: End lets go of it, and nothing may be there to copy before the drag.
      await key(end); await sleep(200); const before = await copied(); await stroke(x, y, l + 4, y, { barrel: true }); const text = await copied();
      return good({ field, from: [x, y], before, text }, before === 'nothing was copied', /127\.0\.0\.1|8186/.test(text), text.length < 60);
    } finally { await key(escape); await key(escape); await key(f11); await sleep(1500); }
  });
}
// The same drags again and again, one of each way in turn: one that is lost now and then is one too many for a hand.
// Firefox stands still for 0.25 to 1 s about 53 s after it opened a page, and this test comes to the same drag at that time in every run. A tap it has
// not clicked yet when the drag begins then clicks into the drag (Hosts 1.1.119, 1.1.121 and 1.1.122 alike, 53087096507). Only when the page itself says that
// it got events late and the tap's click after the drag's press, that one is told as "behind" and made once more; a second one, or anything else, is lost.
const tapCameLate = (v, was) => { const press = v.log.filter(e => e.n === 'mousedown').map(e => Number(e.t.split(' ')[1].split(',')[0])); return v.slow.some(s => s[0] > was.now) && press.includes(200) && press.lastIndexOf(900) > press.indexOf(200); };
async function often(name) {
  await step(`${name}: ${rounds * 3} more drags with the side button`, async () => {
    const y = Math.round(H * 0.5), lost = [], behind = [], ways = Array.from({ length: rounds }, () => ['right', 'down', 'after a tap']).flat(); let count = 0;
    for (let k = 0; k < ways.length; k++) {
      const way = ways[k], n = Math.floor(k / 3), was = await begin(); count++;
      if (way === 'right') await stroke(200, y, 620, y, { barrel: true }); else if (way === 'down') await stroke(200, y - 100, 300, y + 160, { barrel: true });
      else { pen('hover', 900, y); await sleep(30); pen('down', 900, y, { pressure: 0.5 }); await sleep(40); pen('up', 900, y); await sleep(20); await stroke(200, y, 330, y, { barrel: true }, 8); }
      const v = await now(), heard = since(v, was); if (v.page === 'b' && !v.selected && !v.y && quiet(heard) && program === 'firefox' && way === 'after a tap' && !behind.length && tapCameLate(v, was)) { behind.push({ n, at: v.now, late: Math.max(...v.slow.filter(s => s[0] > was.now).map(s => s[1])) }); ways.push(way); }
      else if (v.page !== 'b' || v.selected <= 4 || v.y || !quiet(heard)) lost.push({ n, way, page: v.page, selected: v.selected, y: v.y, heard, log: v.log.map(e => `${e.n}${e.count > 1 ? ' x' + e.count : ''} ${e.t}${e.to ? '..' + e.to : ''}`).join('; ') });
    }
    if (lost.length) throw Error(`${lost.length} of ${count}: ${JSON.stringify(lost)}`); return { count, ...(behind.length ? { behind } : {}) };
  });
}
async function open(name, options) {
  return step(`${name}: the browser over the desktop`, async () => {
    if (options) await until('the session before to be gone', 90_000, async () => (await state()).sessions.length === 0, 500);
    await oneDisplay(); stream = await connect(1600, 900, { audio: false, pen: true, ...options }); if (stream.answer.penInputProtocol !== 'pen-input-v1') throw Error('no pen: ' + JSON.stringify(Object.keys(stream.answer)));
    W = stream.info.sourceWidth; H = stream.info.sourceHeight;
    if (!child && program === 'firefox') {
      // It does not come to the front by itself: on Server 2022 the Host's settings window lay over it and got its F11 (12-31).
      await shell('(New-Object -ComObject Shell.Application).MinimizeAll()'); await sleep(1000);
      const profile = mkdtempSync(join(tmpdir(), 'browser-')); writeFileSync(join(profile, 'user.js'), ['browser.shell.checkDefaultBrowser', 'browser.aboutwelcome.enabled', 'browser.preonboarding.enabled', 'datareporting.policy.dataSubmissionEnabled', 'browser.sessionstore.resume_from_crash'].map(k => `user_pref("${k}", false);\n`).join('') + 'user_pref("termsofuse.bypassNotification", true);\n');
      child = spawn(browser, ['-no-remote', '-profile', profile, 'http://127.0.0.1:8186/a'], { stdio: 'ignore' }); await until('the page', 60_000, () => page, 200); await sleep(2500); await click(Math.round(W / 2), Math.round(H / 2)); await key(f11);
    }
    if (!child) child = spawn(browser, [`--user-data-dir=${mkdtempSync(join(tmpdir(), 'browser-'))}`, '--no-first-run', '--no-default-browser-check', '--start-fullscreen', 'http://127.0.0.1:8186/a'], { stdio: 'ignore' });
    // (After a session ended and another began Firefox was not over the whole screen any more once, 12-31, Server 2025: F11 out of it and in again.)
    const whole = async () => page && page.inner[0] === page.screen[0] && page.inner[1] === page.screen[1]; let again = 0;
    let shown = await until('the page over the whole screen', 15_000, whole, 200).catch(() => null);
    for (; !shown && again < 3; again++) { await key(f11); await sleep(2000); shown = await until('the page over the whole screen', 10_000, whole, 200).catch(() => null); } if (!shown) throw Error('the page is not over the whole screen: ' + JSON.stringify(page));
    // A page that nobody touched is passed over by Back: each is left by a real click.
    if (page.page === 'a') { await sleep(1500); await click(300, link); await on('b'); await sleep(500); await click(300, link); await on('c'); await key(alt, back); await on('b'); }
    if (options?.pointer) { stream.send({ type: 'pointer.hold', on: true }); await until('the first word of the mouse held', 20_000, () => stream.words?.length > 0, 50); await sleep(1500); }
    return { shownMs: shown.ms, again, page: page.page, screen: page.screen, source: [W, H], ratio: page.ratio };
  });
}

async function notepad(name, options) {
  // Notepad's window, and the text in it, by UI Automation.
  const window = "$w=@($A::RootElement.FindAll('Children',[Windows.Automation.Condition]::TrueCondition) | Where-Object { $_.Current.Name -like '*penfield*' })[0]; ", text = window + "$c={ param($k) New-Object Windows.Automation.PropertyCondition($A::ControlTypeProperty,$k) }; $e=$w.FindFirst('Descendants',(& $c ([Windows.Automation.ControlType]::Document))); if (-not $e) { $e=$w.FindFirst('Descendants',(& $c ([Windows.Automation.ControlType]::Edit))) }";
  const find = async what => JSON.parse(await shell(uia + what + told)); let l, y;
  if (!await step(`${name}: Notepad`, async () => {
    if (options) await until('the session before to be gone', 90_000, async () => (await state()).sessions.length === 0, 500);
    await oneDisplay(); stream = await connect(1600, 900, { audio: false, pen: true, ...options }); W = stream.info.sourceWidth; H = stream.info.sourceHeight;
    if (!child) { const file = join(mkdtempSync(join(tmpdir(), 'notepad-')), 'penfield.txt'); writeFileSync(file, Array.from({ length: 60 }, (_, n) => `line ${n} the quick brown fox jumps over the lazy dog and runs away over the hills and far away`).join('\r\n')); child = spawn(browser, [file], { stdio: 'ignore' }); await sleep(3000); }
    if (options?.pointer) { stream.send({ type: 'pointer.hold', on: true }); await until('the first word of the mouse held', 20_000, () => stream.words?.length > 0, 50); await sleep(1500); }
    const field = await find(text); l = field.at[0]; y = field.at[1] + 90; return field;
  })) return;
  await step(`${name}: Notepad: a drag with the side button selects`, async () => {
    await click(l + 500, y); const before = await copied(); await stroke(l + 60, y, l + 260, y, { barrel: true }); const open = await menu(), one = await copied();
    return good({ before, open, one }, before === 'nothing was copied', !open, one !== before, one.length > 8, one.length < 60);
  });
  await step(`${name}: Notepad: a drag down with the side button selects lines`, async () => {
    await click(l + 500, y); await stroke(l + 60, y, l + 120, y + 90, { barrel: true }, 8); const open = await menu(), lines = await copied(); return good({ open, lines }, !open, lines.split('\n').length > 3);
  });
  await step(`${name}: Notepad: a tap with the side button opens its menu`, async () => {
    await click(l + 500, y); pen('hover', l + 60, y, { barrel: true }); await sleep(60); pen('down', l + 60, y, { barrel: true, pressure: 0.5 }); await sleep(60); pen('up', l + 60, y, { barrel: true }); await sleep(60); pen('out', l + 60, y); await sleep(1000);
    const open = await menu(); await key(escape); await sleep(300); const after = await menu(); return good({ open, after }, open, !after);
  });
  await step(`${name}: Notepad: a drag of its title with the side button moves the window`, async () => {
    const was = (await find(window + '$e=$w')).at, x = Math.round((was[0] + was[2]) / 2); await stroke(x, was[1] + 16, x + 90, was[1] + 76, { barrel: true }); const now = (await find(window + '$e=$w')).at;
    await stroke(x + 90, was[1] + 76, x, was[1] + 16, { barrel: true }); const back = (await find(window + '$e=$w')).at; return good({ was, now, back }, Math.abs(now[0] - was[0] - 90) <= 12, Math.abs(now[1] - was[1] - 60) <= 12, Math.abs(back[0] - was[0]) <= 24);
  });
}
await step('signIn', signIn);
if (program === 'notepad') {
  await notepad('worker'); await stream?.stop?.().catch?.(() => null); stream?.ws?.close?.(); await sleep(1500); await notepad('helper', { pointer: 'hold' });
} else {
if (await open('worker')) { await strokes('worker'); await often('worker'); }
await stream?.stop?.().catch?.(() => null); stream?.ws?.close?.(); await sleep(1500);
if (await open('helper', { pointer: 'hold' })) { await strokes('helper'); await often('helper'); }
}
await stream?.stop?.().catch?.(() => null); stream?.ws?.close?.();
if (child) try { execFileSync('taskkill', ['/IM', basename(browser), '/T', '/F'], { stdio: 'ignore' }); } catch { /* it had ended */ }
if (program === 'firefox') await shell('(New-Object -ComObject Shell.Application).UndoMinimizeALL()').catch(() => null);
await signOut?.().catch(() => null); server.close();
process.exit(steps.every(s => s.ok) ? 0 : 1);
