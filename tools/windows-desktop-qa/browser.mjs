// The pen's side button in a real browser at a real desktop (run.ps1, where Naver Whale is installed). Whale takes a drag with the right
// button, which the side button is to a program, for its mouse gestures: Back, Forward, the page's ends. The Host gives it such a drag as
// the left button's (pen-button-drag-v1), so that it selects, as in every other program; a tap with the button stays a right click and a
// drag without it scrolls. Twice: as the Host's own worker gives it to Windows, and through its SYSTEM helper (the mouse held).
//   node browser.mjs <origin> <control> <out folder> <browser.exe>
// The page says by itself what it got (only the browser asked for is listened to: Whale's program that was started ends and leaves another one
// running, which spoke for Edge in run 52896586359): it is served from here, has one page before it and one after it, and a drag that went back or
// forward shows by the page that speaks.
import { createServer } from 'node:http';
import { spawn, execFileSync } from 'node:child_process';
import { mkdtempSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, join } from 'node:path';
import { connect, oneDisplay, out, signIn, signOut, sleep, state, until } from './viewer.mjs';

const browser = process.argv[5], mine = { whale: 'Whale/', msedge: 'Edg/' }[basename(browser, '.exe')], steps = []; let stream, page = null, heard = 0;
async function step(name, run) {
  const began = performance.now(), row = { name }; steps.push(row);
  try { row.value = await run(); row.ok = true; } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 1200); }
  row.ms = Math.round(performance.now() - began); console.log(`${(performance.now() / 1000).toFixed(1).padStart(6)} ${row.ok ? 'PASS' : 'FAIL'} ${name} ${JSON.stringify(row.value ?? row.error)}`);
  writeFileSync(join(out, `browser-${basename(browser, '.exe')}.json`), JSON.stringify({ browser, steps, closed: stream?.closed }, null, 1)); return row.ok;
}
const next = { a: 'b', b: 'c', c: 'a' };
// The link stands lower than the bars a browser over the whole screen lets down when the mouse comes to the top (a click at 40 px met those, 12-31).
const link = 230, html = name => `<!doctype html><meta charset="utf-8"><title>${name}</title><body style="margin:0;font:22px sans-serif;white-space:nowrap"><a href="/${next[name]}" style="display:block;margin-top:${link - 45}px;height:90px;background:#dde">next</a>${
  Array.from({ length: 200 }, (_, n) => `<p>line ${n} the quick brown fox jumps over the lazy dog and runs away over the hills and far away again and again</p>`).join('')}<script>
const seen = []; for (const n of ['pointerdown', 'pointerup', 'pointercancel', 'contextmenu', 'dblclick']) addEventListener(n, e => seen.push(n + ' ' + (e.pointerType || '') + ' ' + e.button), true);
setInterval(() => fetch('/state', { method: 'POST', body: JSON.stringify({ page: '${name}', selected: String(getSelection()).length, y: Math.round(scrollY), inner: [innerWidth, innerHeight], screen: [screen.width, screen.height], ratio: devicePixelRatio, focus: document.hasFocus(), agent: navigator.userAgent, seen: seen.slice(-6), events: seen.length }) }).catch(() => {}), 60);
</script></body>`;
const server = createServer((q, r) => {
  if (q.method === 'POST') { let text = ''; q.on('data', d => { text += d; }); q.on('end', () => { try { const said = JSON.parse(text); if (!mine || said.agent.includes(mine)) { page = said; heard++; } } catch { /* cut off by a page that went away */ } r.end(); }); return; }
  const name = q.url.slice(1, 2); if (!next[name]) { r.statusCode = 404; r.end(); return; } r.setHeader('content-type', 'text/html; charset=utf-8'); r.setHeader('cache-control', 'no-store'); r.end(html(name));
}).listen(8186, '127.0.0.1');
const good = (value, ...tests) => { if (!tests.every(Boolean)) throw Error(JSON.stringify({ failed: tests.map((t, n) => t ? null : n).filter(n => n !== null), ...value })); return value; };

let W = 0, H = 0, child = null;
// The mouse and the keys say for which picture they are meant (stream.at); without it the Host passes them over once the size has changed.
const at = (x, y) => ({ x: x / (W - 1), y: y / (H - 1) }), here = (x, y) => stream.at(x / (W - 1), y / (H - 1)), say = m => stream.send({ type: 'input', ...m });
const pen = (phase, x, y, extra = {}) => say({ event: 'pen', phase, ...at(x, y), ...extra });
const click = async (x, y) => { say({ event: 'move', ...here(x, y) }); await sleep(60); for (const down of [true, false]) { say({ event: 'button', button: 'left', down, ...here(x, y) }); await sleep(50); } };
// Windows' numbers of the keys: the virtual key, the scan code, whether it is one of the extended ones.
const alt = [0x12, 0x38, false], back = [0x25, 0x4B, true], forward = [0x27, 0x4D, true], home = [0x24, 0x47, true], escape = [0x1B, 0x01, false];
const key = async (...keys) => { const tell = down => ([vk, scan, extended]) => say({ event: 'key', vk, scan, down, extended, ...stream.at() }); keys.forEach(tell(true)); await sleep(40); keys.reverse().forEach(tell(false)); };
// What the page says from now on, not what it said before.
const now = async () => { const from = heard; await until('the page', 8000, () => heard > from + 2, 30); return page; };
const on = (name, ms = 8000) => until('page ' + name, ms, async () => (await now()).page === name, 60).catch(error => { throw Error(error.message + ': ' + JSON.stringify(page)); });
async function stroke(x0, y0, x1, y1, extra, of = 30) {
  pen('hover', x0, y0, extra); await sleep(60); pen('down', x0, y0, { pressure: 0.5, ...extra }); await sleep(20);
  for (let n = 1; n <= of; n++) { pen('move', x0 + (x1 - x0) * n / of, y0 + (y1 - y0) * n / of, { pressure: 0.5, ...extra }); await sleep(12); }
  pen('up', x1, y1, extra); await sleep(40); pen('out', x1, y1); await sleep(1200);
}
// Page b, at its top, with nothing selected and no menu open.
async function begin() {
  await key(escape); for (let n = 0; n < 3 && (await now()).page !== 'b'; n++) { await key(alt, page.page === 'a' ? forward : back); await sleep(900); }
  await key(home); await click(W - 60, H - 60); await sleep(400); const v = await now();
  if (v.page !== 'b' || v.selected || v.y) throw Error('not at the beginning: ' + JSON.stringify(v)); return v;
}
async function strokes(name) {
  const y = Math.round(H * 0.5);
  for (const [way, x0, x1] of [['right', 200, 620], ['left', 620, 200]]) await step(`${name}: a drag to the ${way} with the side button selects`, async () => {
    const was = await begin(); await stroke(x0, y, x1, y, { barrel: true }); const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y, seen: v.seen.slice(was.events ? -3 : 0) }, v.page === 'b', v.selected > 8, v.y === 0);
  });
  await step(`${name}: a drag down with the side button selects lines`, async () => { await begin(); await stroke(200, y - 100, 300, y + 160, { barrel: true }); const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y }, v.page === 'b', v.selected > 100, v.y === 0); });
  // For half a second after a pen a browser passes over the mouse's moves and releases (12-31, tools/probes/pen/pen-then-mouse.ps1).
  await step(`${name}: a short drag with the side button right after a tap of the pen selects`, async () => {
    await begin(); pen('hover', 900, y); await sleep(30); pen('down', 900, y, { pressure: 0.5 }); await sleep(40); pen('up', 900, y); await sleep(20); await stroke(200, y, 330, y, { barrel: true }, 8);
    const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y, seen: v.seen }, v.page === 'b', v.selected > 4 && v.selected < 30, v.y === 0);
  });
  // All of this drag's movements come within that half second, and the pen rests before it is lifted.
  await step(`${name}: the same with a rest before the lift selects`, async () => {
    const held = { barrel: true, pressure: 0.5 };
    await begin(); pen('hover', 900, y); await sleep(30); pen('down', 900, y, { pressure: 0.5 }); await sleep(40); pen('up', 900, y); await sleep(20); pen('hover', 200, y, { barrel: true }); await sleep(40); pen('down', 200, y, held); await sleep(20);
    for (let n = 1; n <= 8; n++) { pen('move', 200 + 130 * n / 8, y, held); await sleep(12); } for (let n = 0; n < 12; n++) { pen('move', 330, y, held); await sleep(60); }
    pen('up', 330, y, { barrel: true }); await sleep(40); pen('out', 330, y); await sleep(1200); const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y }, v.page === 'b', v.selected > 4 && v.selected < 30, v.y === 0);
  });
  // Not a word selected by it: with a pen's two taps neither browser selects anything (12-31, run 52901441378).
  await step(`${name}: two taps are a double click`, async () => {
    await begin(); for (let n = 0; n < 2; n++) { for (let k = 0; k < 4; k++) { pen('hover', 400, y); await sleep(20); } pen('down', 400, y, { pressure: 0.5 }); await sleep(50); pen('up', 400, y); } await sleep(60); pen('out', 400, y); await sleep(1000);
    const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y, seen: v.seen }, v.page === 'b', v.seen.some(s => s.startsWith('dblclick')), v.y === 0);
  });
  await step(`${name}: a tap with the side button is a right click`, async () => {
    const was = await begin(); pen('hover', 400, y, { barrel: true }); await sleep(60); pen('down', 400, y, { barrel: true, pressure: 0.5 }); await sleep(40); pen('move', 403, y + 2, { barrel: true, pressure: 0.5 }); await sleep(40); pen('up', 403, y + 2, { barrel: true }); await sleep(60); pen('out', 403, y + 2); await sleep(800);
    // A page under an open menu may say nothing.
    await key(escape); const v = await now(), since = v.seen.slice(-(v.events - was.events) || v.seen.length); return good({ page: v.page, selected: v.selected, since }, v.page === 'b', since.some(s => s.startsWith('contextmenu')), !since.some(s => /pointerdown mouse 0/.test(s)));
  });
  await step(`${name}: a drag without the button scrolls`, async () => { await begin(); await stroke(400, y + 200, 400, y - 200, {}); const v = await now(); return good({ page: v.page, selected: v.selected, y: v.y }, v.page === 'b', v.selected === 0, v.y > 100); });
}
async function open(name, options) {
  return step(`${name}: the browser over the desktop`, async () => {
    if (options) await until('the session before to be gone', 90_000, async () => (await state()).sessions.length === 0, 500);
    await oneDisplay(); stream = await connect(1600, 900, { audio: false, pen: true, ...options }); if (stream.answer.penInputProtocol !== 'pen-input-v1') throw Error('no pen: ' + JSON.stringify(Object.keys(stream.answer)));
    W = stream.info.sourceWidth; H = stream.info.sourceHeight;
    if (!child) child = spawn(browser, [`--user-data-dir=${mkdtempSync(join(tmpdir(), 'browser-'))}`, '--no-first-run', '--no-default-browser-check', '--start-fullscreen', 'http://127.0.0.1:8186/a'], { stdio: 'ignore' });
    const shown = await until('the page over the whole screen', 60_000, async () => page && page.inner[0] === page.screen[0] && page.inner[1] === page.screen[1], 200);
    // A page that nobody touched is passed over by Back: each is left by a real click.
    if (page.page === 'a') { await sleep(1500); await click(300, link); await on('b'); await sleep(500); await click(300, link); await on('c'); await key(alt, back); await on('b'); }
    if (options?.pointer) { stream.send({ type: 'pointer.hold', on: true }); await until('the first word of the mouse held', 20_000, () => stream.words?.length > 0, 50); await sleep(1500); }
    return { shownMs: shown.ms, page: page.page, screen: page.screen, source: [W, H], ratio: page.ratio };
  });
}

await step('signIn', signIn);
if (await open('worker')) await strokes('worker');
await stream?.stop?.().catch?.(() => null); stream?.ws?.close?.(); await sleep(1500);
if (await open('helper', { pointer: 'hold' })) await strokes('helper');
await stream?.stop?.().catch?.(() => null); stream?.ws?.close?.();
if (child) try { execFileSync('taskkill', ['/IM', basename(browser), '/T', '/F'], { stdio: 'ignore' }); } catch { /* it had ended */ }
await signOut?.().catch(() => null); server.close();
process.exit(steps.every(s => s.ok) ? 0 : 1);
