// The lock screen of a PC without a console, as the apps open it (lock-console-v1): this machine is an approved local PC of the real server
// (server.mjs, PROBE_PC), its Windows is locked (lock-screen.ps1), and this is the page in the app: the same requests, the same RFB.
//   node lock-screen.mjs <origin> <control> <out folder> <how>
// how, with commas: what to do once the picture is there.
//   key | click      the picture of the clock goes away for the password: a key, or a click in the middle
//   wrong            a wrong password first, which must not open anything
//   places | letters the password by the places of the keys, as a page on a PC sends it, or by its characters, as a phone does
//   none             the account has no password: Enter alone
//   watch            only looks (with key or click: also at what comes after it), and leaves again while Windows stays locked
//   refused          this Windows asks for Ctrl+Alt+Del: the page has to be told so, and shown nothing
//   stream           after the unlock the desktop is connected to and has to show its first picture
// LOCK_PASSWORD: the password. Writes lock-<name>.json and the pictures it saw as PNG.
import { request } from 'node:http';
import { deflateSync, crc32 } from 'node:zlib';
import { writeFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { join } from 'node:path';
import { bearer, connect, desktop, oneDisplay, out, signIn, signOut, sleep, until } from './viewer.mjs';

const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
const [origin] = process.argv.slice(2), how = process.argv[5].split(','), name = process.argv[6] ?? how.join('-'), password = process.env.LOCK_PASSWORD ?? '';
const secure = process.env.PROBE_HTTPS_ORIGIN, port = Number(new URL(origin).port), proxied = { Host: new URL(secure).host, 'X-Forwarded-Proto': 'https' };
const began = performance.now(), ms = () => Math.round(performance.now() - began), told = { name, how, steps: [] };
const say = (what, value) => { told.steps.push({ ms: ms(), what, value }); console.log(String(ms()).padStart(7), what, value === undefined ? '' : JSON.stringify(value)); writeFileSync(join(out, `lock-${name}.json`), JSON.stringify(told, null, 1)); };
const call = (path, { method = 'GET', data, form, cookie, csrf, app } = {}) => new Promise((done, fail) => {
  const bytes = form !== undefined ? Buffer.from(form) : data !== undefined ? Buffer.from(JSON.stringify(data)) : null;
  const q = request({ hostname: '127.0.0.1', port, path, method, headers: { ...proxied, Origin: secure, ...(app ? { Authorization: 'Bearer ' + bearer() } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(csrf ? { 'X-Multitap-Console-CSRF': csrf } : {}),
    ...(bytes ? { 'Content-Type': form !== undefined ? 'application/x-www-form-urlencoded' : 'application/json', 'Content-Length': bytes.length } : {}) } }, r => {
    const parts = []; r.on('data', part => parts.push(part)); r.on('end', () => { const text = Buffer.concat(parts).toString(); let body = null; try { body = JSON.parse(text); } catch { } done({ status: r.statusCode, headers: r.headers, body }); }); });
  q.on('error', fail); q.end(bytes);
});
const listed = async () => (await call('/api/v1/desktops', { app: true })).body?.desktops?.[0];

function png(path, width, height, rgba) {
  const rows = Buffer.alloc((width * 4 + 1) * height); for (let y = 0; y < height; y++) rgba.copy(rows, y * (width * 4 + 1) + 1, y * width * 4, (y + 1) * width * 4);
  const part = (type, data) => { const body = Buffer.concat([Buffer.from(type), data]), whole = Buffer.alloc(body.length + 8); whole.writeUInt32BE(data.length, 0); body.copy(whole, 4); whole.writeUInt32BE(crc32(body), body.length + 4); return whole; };
  const head = Buffer.alloc(13); head.writeUInt32BE(width, 0); head.writeUInt32BE(height, 4); head.set([8, 6, 0, 0, 0], 8);
  writeFileSync(path, Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 13, 10, 26, 10]), part('IHDR', head), part('IDAT', deflateSync(rows)), part('IEND', Buffer.alloc(0))]));
}

// What noVNC does with the connection, without its page: every message is read to its end, or this fails.
class Screen {
  constructor(path, cookie) {
    this.bytes = Buffer.alloc(0); this.updates = 0; this.pixels = 0; this.cursors = 0; this.changed = 0; this.keysByPlace = false; this.over = null;
    this.ws = new WebSocket(`ws://127.0.0.1:${port}${path}`, { headers: { ...proxied, Origin: secure, Cookie: cookie }, perMessageDeflate: false });
    this.ws.on('message', (data, binary) => { if (!binary) return; this.bytes = Buffer.concat([this.bytes, data]); this.wake?.(); });
    this.ended = new Promise(done => { this.ws.on('close', (code, reason) => { this.over = { code, reason: String(reason), at: ms() }; this.wake?.(); done(this.over); }); }); this.ws.on('error', error => { this.error = String(error); });
  }
  async read(count) { while (this.bytes.length < count) { if (this.over) throw Error('ended: ' + JSON.stringify({ ...this.over, error: this.error })); await new Promise(done => { this.wake = done; setTimeout(done, 500); }); } const part = this.bytes.subarray(0, count); this.bytes = this.bytes.subarray(count); return part; }
  send(...bytes) { this.ws.send(Buffer.concat(bytes.map(b => Buffer.isBuffer(b) ? b : Buffer.from(b)))); }
  ask(again) { const b = Buffer.alloc(10); b[0] = 3; b[1] = again ? 1 : 0; b.writeUInt16BE(this.width, 6); b.writeUInt16BE(this.height, 8); this.send(b); }
  async open() {
    if (String(await this.read(12)) !== 'RFB 003.008\n') throw Error('not RFB 3.8'); this.send(Buffer.from('RFB 003.008\n'));
    const types = await this.read((await this.read(1))[0]); if (!types.includes(1)) throw Error('security ' + [...types]); this.send([1]);
    if ((await this.read(4)).readUInt32BE() !== 0) throw Error('refused'); this.send([1]);
    const init = await this.read(24); this.size(init.readUInt16BE(0), init.readUInt16BE(2)); await this.read(init.readUInt32BE(20));
    this.send([0, 0, 0, 0, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 0, 8, 16, 0, 0, 0]);
    const kinds = [1, 0, -223, -239, -258, -261], b = Buffer.alloc(4 + kinds.length * 4); b[0] = 2; b.writeUInt16BE(kinds.length, 2); kinds.forEach((k, i) => b.writeInt32BE(k, 4 + i * 4)); this.send(b);
    this.ask(false); this.run = this.loop().catch(error => { this.failed = String(error.message ?? error); });
  }
  size(width, height) { this.width = width; this.height = height; this.rgba = Buffer.alloc(width * height * 4); }
  async loop() {
    for (;;) {
      const type = (await this.read(1))[0]; if (type === 2) continue; if (type !== 0) throw Error('message ' + type);
      let rects = (await this.read(3)).readUInt16BE(1), touched = 0;
      for (; rects > 0; rects--) {
        const h = await this.read(12), x = h.readUInt16BE(0), y = h.readUInt16BE(2), w = h.readUInt16BE(4), t = h.readUInt16BE(6), kind = h.readInt32BE(8);
        if (kind === -223) { this.size(w, t); this.ask(false); }
        else if (kind === -258) this.keysByPlace = true;
        else if (kind === -261) this.lights = (await this.read(1))[0];
        else if (kind === -239) { await this.read(w * t * 4 + Math.ceil(w / 8) * t); this.cursors++; this.cursor = [w, t]; }
        else if (kind === 0) { const data = await this.read(w * t * 4); for (let n = 0; n < t; n++) data.copy(this.rgba, ((y + n) * this.width + x) * 4, n * w * 4, (n + 1) * w * 4); touched += w * t; }
        else throw Error('encoding ' + kind);
      }
      this.updates++; if (touched) { this.pixels += touched; this.changed = ms(); } this.ask(true);
    }
  }
  // How much of the picture is not black, and how many colours it has: a lock screen has both, an empty canvas neither.
  look() { const seen = new Set(); let lit = 0; for (let i = 0; i < this.rgba.length; i += 4) { const v = this.rgba.readUInt32LE(i) & 0xffffff; if (v) lit++; if (seen.size < 5000) seen.add(v); } return { size: [this.width, this.height], lit: +(lit / (this.rgba.length / 4)).toFixed(3), colours: seen.size }; }
  save(what) { const opaque = Buffer.from(this.rgba); for (let i = 3; i < opaque.length; i += 4) opaque[i] = 255; png(join(out, `lock-${name}-${what}.png`), this.width, this.height, opaque); return this.look(); }
  // The picture stands still for so long.
  async still(quietMs, limitMs) { const from = ms(); while (ms() - from < limitMs) { if (this.over || ms() - this.changed >= quietMs) return; await sleep(50); } }
  place(scan, sym, down) { const b = Buffer.alloc(12); b[0] = 255; b.writeUInt16BE(down ? 1 : 0, 2); b.writeUInt32BE(sym, 4); b.writeUInt32BE(scan, 8); this.send(b); }
  letter(sym, down) { const b = Buffer.alloc(8); b[0] = 4; b[1] = down ? 1 : 0; b.writeUInt32BE(sym, 4); this.send(b); }
  async press(scan, sym) { if (scan && this.keysByPlace) { this.place(scan, sym, true); await sleep(20); this.place(scan, sym, false); } else { this.letter(sym, true); await sleep(20); this.letter(sym, false); } await sleep(20); }
  pointer(x, y, buttons) { const b = Buffer.alloc(6); b[0] = 5; b[1] = buttons; b.writeUInt16BE(x, 2); b.writeUInt16BE(y, 4); this.send(b); }
}
const scans = Object.fromEntries([['1234567890-=', 2], ['qwertyuiop[]', 16], ['asdfghjkl;', 30], ['zxcvbnm,./', 44]].flatMap(([row, from]) => [...row].map((c, n) => [c, from + n])));
async function type(screen, text, byPlace) {
  for (const c of text) {
    const sym = c.codePointAt(0), upper = /[A-Z]/.test(c), scan = scans[c.toLowerCase()];
    if (!byPlace) { await screen.press(0, sym); continue; }
    if (!scan) throw Error('no place for ' + c); if (upper) { screen.place(0x2a, 0xffe1, true); await sleep(20); }
    await screen.press(scan, sym); if (upper) { screen.place(0x2a, 0xffe1, false); await sleep(20); }
  }
}
const enter = screen => screen.press(0x1c, 0xff0d);

let bad = null;
try {
  await signIn(); const id = (await listed()).id, kind = (await listed()).kind;
  const offer = await until('the Console to be offered', 30_000, async () => (await listed())?.consoleWebViewProtocol === 'console-webview-v1', 100); say('offered', { id: id.slice(0, 3), kind, waitedMs: offer.ms, canConnect: (await listed()).canConnect });
  const issued = await call(`/api/v1/desktops/${id}/console-webview`, { method: 'POST', data: {}, app: true }); if (issued.status !== 200) throw Error('console-webview ' + issued.status + JSON.stringify(issued.body));
  const attached = await call(issued.body.path, { method: 'POST', form: 'code=' + issued.body.code }), cookie = attached.headers['set-cookie'][0].split(';')[0], csrf = (await call('/console/api/session', { cookie })).body.csrfToken;
  const asked = ms(), grant = await call(`/console/api/desktops/${id}/connect`, { method: 'POST', data: {}, cookie, csrf }); if (grant.status !== 200 || grant.body.screen !== 'host') throw Error('connect ' + grant.status + JSON.stringify(grant.body));
  const screen = new Screen(grant.body.wsPath, cookie);
  if (how.includes('refused')) { const over = await Promise.race([screen.ended, sleep(15_000)]); say('refused', { ...over, bytes: screen.bytes.length }); if (over?.reason !== 'console_needs_sas') throw Error('not refused as asking for Ctrl+Alt+Del'); await signOut(); process.exit(0); }
  await screen.open(); await until('the first picture', 15_000, () => { if (screen.over || screen.failed) throw Error(JSON.stringify([screen.over, screen.failed])); return screen.updates > 0 && screen.pixels > 0; });
  say('first picture', { ms: ms() - asked, ...screen.save('1-first'), keysByPlace: screen.keysByPlace, cursor: screen.cursor });
  // The clock alone, white on black, is a lock screen too: Windows had not drawn its background for a minute on one of GitHub's machines.
  await until('a picture with something on it', 10_000, () => screen.look().lit > 0.002 && screen.look().colours > 8, 200).catch(error => { throw Error(error.message + JSON.stringify(screen.save('black'))); });
  await screen.still(1500, 6000); say('it stands still', { ...screen.save('2-still'), updates: screen.updates, megabytes: +(screen.pixels * 4 / 1048576).toFixed(1) });
  const leave = async () => { screen.ws.close(); await screen.ended; say('left', { locked: (await listed()).consoleWebViewProtocol ?? null }); };
  if (how.includes('watch') && !how.includes('key') && !how.includes('click')) { screen.pointer(screen.width >> 1, screen.height >> 1, 0); await sleep(3000); await leave(); }
  else {
    const before = screen.pixels;
    if (how.includes('click')) { screen.pointer(screen.width >> 1, screen.height >> 1, 0); await sleep(100); screen.pointer(screen.width >> 1, screen.height >> 1, 1); await sleep(80); screen.pointer(screen.width >> 1, screen.height >> 1, 0); } else await screen.press(0x39, 0x20);
    await until('the picture to change', 8000, () => screen.over || screen.pixels > before); await sleep(700); await screen.still(1000, 8000); if (!screen.over) say('after the ' + (how.includes('click') ? 'click' : 'key'), screen.save('3-asks'));
    if (how.includes('watch')) { if (screen.over) throw Error('ended: ' + JSON.stringify(screen.over)); await leave(); await signOut(); process.exit(0); }
    const byPlace = !how.includes('letters');
    if (how.includes('wrong')) {
      await type(screen, 'nope-1', byPlace); await enter(screen); await sleep(4000); await screen.still(1000, 8000);
      if (screen.over) throw Error('ended after a wrong password: ' + JSON.stringify(screen.over)); say('a wrong password', { ...screen.save('4-wrong'), offered: (await listed()).consoleWebViewProtocol ?? null }); await enter(screen); await sleep(1500);
    }
    if (!how.includes('none')) { await type(screen, password, byPlace); await sleep(300); say('the password is typed', screen.save('5-typed')); }
    const sent = ms(); if (!screen.over) await enter(screen);
    const over = await Promise.race([screen.ended, sleep(25_000)]); if (!over) { say('still locked', screen.save('6-still-locked')); throw Error('not unlocked within 25 s'); }
    say('ended', { ...over, afterMs: over.at - sent }); if (over.reason !== 'console_unlocked') throw Error('it ended with ' + over.reason);
    const back = await until('the desktop to be ready for a stream', 30_000, async () => { const d = await listed(); return d.canConnect && !d.consoleWebViewProtocol && d.host?.capabilities?.streaming; }, 100); say('ready for a stream', { ms: back.ms });
    if (how.includes('stream')) { await oneDisplay(); const at = ms(), stream = await connect(1600, 900, { audio: false }); await stream.pictures(30, 15_000); say('the stream', { firstPictureMs: stream.firstPictureMs, afterMs: ms() - at, size: [stream.info.sourceWidth, stream.info.sourceHeight] }); await stream.stop(); }
  }
  await signOut();
} catch (error) { bad = String(error.message ?? error); say('FAILED', bad); await signOut().catch(() => {}); }
process.exit(bad ? 1 : 0);
