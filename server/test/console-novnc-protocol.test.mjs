// Execute the pinned official noVNC serializers with memory-only sockets.
// No DOM, foreground window, network, guest or native input is used here.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { ConsoleRfb } from '../src/console-rfb.mjs';
import { encodings } from '../admin/console/vendor/novnc/1.7.0/core/encodings.js';

const source = readFileSync(new URL('../admin/console/vendor/novnc/1.7.0/core/rfb.js', import.meta.url), 'utf8');
const banner = Buffer.from('RFB 003.008\n');
const nativeFormat = Buffer.from([32,24,0,1,0,255,0,255,0,255,16,8,0,0,0,0]);
const rgbx = Buffer.from([32,24,0,1,0,255,0,255,0,255,0,8,16,0,0,0]);
function official(h264 = false) {
  const RFB = {}, context = vm.createContext({ RFB, encodings, supportsWebCodecsH264Decode: h264 });
  const start = source.indexOf('RFB.messages = {'), end = source.indexOf('RFB.cursors = {', start);
  assert.ok(start > 0 && end > start);
  vm.runInContext(source.slice(start, end), context, { timeout: 1000 });
  const method = source.indexOf('    _sendEncodings() {'), next = source.indexOf('\n    /* RFB protocol initialization states:', method);
  assert.ok(method > 0 && next > method);
  const sendEncodings = vm.runInContext('({' + source.slice(method, next) + '})._sendEncodings', context, { timeout: 1000 });
  return { messages: RFB.messages, sendEncodings };
}
function socket() {
  let pending = [];
  const frames = [];
  return { frames,
    sQpush8(value) { pending.push(value & 255); },
    sQpush16(value) { pending.push((value >>> 8) & 255, value & 255); },
    sQpush32(value) { pending.push((value >>> 24) & 255, (value >>> 16) & 255, (value >>> 8) & 255, value & 255); },
    flush() { frames.push(Buffer.from(pending)); pending = []; },
  };
}
function init(width = 2, height = 2) {
  const bytes = Buffer.alloc(24); bytes.writeUInt16BE(width, 0); bytes.writeUInt16BE(height, 2); nativeFormat.copy(bytes, 4); return bytes;
}
function fixture({ profile = 'novnc', fragmented = false, clipboardPolicy, size = [2, 2] } = {}) {
  const up = [], down = [];
  const rfb = new ConsoleRfb({ password: 'server-only', profile, clipboardPolicy, qemuKeyboard: true,
    upstream: b => up.push(Buffer.from(b)), downstream: b => down.push(Buffer.from(b)), ready() {} });
  const feed = (side, bytes) => { if (fragmented) for (const byte of bytes) rfb[side](Buffer.from([byte])); else rfb[side](bytes); };
  feed('upstream', Buffer.concat([banner, Buffer.from([1,1]), Buffer.alloc(4), init(...size)]));
  feed('downstream', Buffer.concat([banner, Buffer.from([1,1])]));
  return { rfb, up, down, feed };
}
function update(encoding, width = 2, height = 2, x = 0, y = 0) {
  const bytes = Buffer.alloc(16); bytes.writeUInt16BE(1, 2); bytes.writeUInt16BE(x, 4); bytes.writeUInt16BE(y, 6);
  bytes.writeUInt16BE(width, 8); bytes.writeUInt16BE(height, 10); bytes.writeInt32BE(encoding, 12); return bytes;
}
function encodingMessage(values) {
  const bytes = Buffer.alloc(4 + values.length * 4); bytes[0] = 2; bytes.writeUInt16BE(values.length, 2);
  values.forEach((value, i) => bytes.writeInt32BE(value, 4 + 4 * i)); return bytes;
}
function encodingValues(bytes) { return Array.from({ length: bytes.readUInt16BE(2) }, (_, i) => bytes.readInt32BE(4 + i * 4)); }
function cutText(bytes, client = true) {
  const header = Buffer.alloc(8); header[0] = client ? 6 : 3; header.writeUInt32BE(bytes.length, 4); return Buffer.concat([header, bytes]);
}

for (const fragmented of [false, true]) test(`official noVNC RGBX and raw/cursor/copy/resize bytes stay exact (${fragmented ? 'bytewise' : 'coalesced'})`, () => {
  const f = fixture({ fragmented }), wire = socket(); official().messages.pixelFormat(wire, 24, true);
  assert.deepEqual(wire.frames[0].subarray(4), rgbx);
  assert.deepEqual(f.up.at(-1), wire.frames[0], 'QEMU is requested to produce RGBX directly');
  assert.deepEqual(f.down.at(-1).subarray(4,20), rgbx, 'browser ServerInit describes the same pixels');
  f.feed('downstream', wire.frames[0]);
  const pixels = Buffer.from([255,0,0,0, 0,255,0,0, 0,0,255,0, 255,255,255,0]);
  const cursor = Buffer.from([255,0,0,0, 0,255,0,0, 0xc0]);
  const copy = Buffer.from([0,1,0,1]);
  const bytes = Buffer.concat([update(0), pixels, update(-239,2,1,1,0), cursor, update(1,1,1), copy, update(-223,3,2)]);
  const before = f.down.length; f.feed('upstream', bytes);
  assert.deepEqual(Buffer.concat(f.down.slice(before)), bytes);
  assert.equal(f.rfb.width, 3); assert.equal(f.rfb.height, 2); f.rfb.close();
});

for (const h264 of [false, true]) test(`official noVNC encoding advertisement is bounded and filters unsupported compression (H264=${h264})`, () => {
  const f = fixture(), wire = socket(), api = official(h264);
  api.sendEncodings.call({ _fbDepth:24, _qualityLevel:6, _compressionLevel:2, _sock:wire });
  const offered = wire.frames[0]; assert.equal(offered.readUInt16BE(2), h264 ? 25 : 24);
  f.rfb.downstream(offered);
  assert.deepEqual(encodingValues(f.up.at(-1)), [1,0,-223,-258,-261,-239]);
  const native = fixture({ profile:'native' }); assert.throws(() => native.rfb.downstream(offered), e => e.code === 'console_limits_exceeded');
  native.rfb.close(); f.rfb.close();
});

test('browser count, duplicate and unknown encoding handling never widens native/frame/input limits', () => {
  const f = fixture(); f.rfb.downstream(encodingMessage([0,0,1,1,-239,16,50,-309]));
  assert.deepEqual(encodingValues(f.up.at(-1)), [0,1,-239]);
  f.rfb.downstream(encodingMessage([16,50,-309])); assert.deepEqual(encodingValues(f.up.at(-1)), [0]);
  const tooMany = Buffer.from([2,0,0,65]); assert.throws(() => f.rfb.downstream(tooMany), e => e.code === 'console_limits_exceeded'); f.rfb.close();
  for (const bytes of [Buffer.from([150]), Buffer.from([251]), update(16), Buffer.from([0,0,0x10,1])]) {
    const current = fixture(); assert.throws(() => bytes[0] === 0 ? current.rfb.upstream(bytes) : current.rfb.downstream(bytes)); current.rfb.close();
  }
});

test('browser refuses incompatible pixel format changes before any QEMU forwarding', () => {
  for (const format of [nativeFormat, Buffer.from([32,24,1,1,0,255,0,255,0,255,0,8,16,0,0,0]), Buffer.alloc(16)]) {
    const f = fixture(), before = f.up.length;
    assert.throws(() => f.rfb.downstream(Buffer.concat([Buffer.alloc(4),format])), e => e.code === 'console_rfb_unsupported');
    assert.equal(f.up.length,before); f.rfb.close();
  }
});

test('official QEMU key presses/releases need QEMU ACK alone in browser, while native still requires LED ACK', () => {
  for (const profile of ['native','novnc']) {
    const f = fixture({ profile }), wire = socket(), api = official();
    f.rfb.downstream(encodingMessage([0,-258,-261])); f.rfb.upstream(update(-258));
    api.messages.QEMUExtendedKeyEvent(wire, 0xffea, 1, 0xe038);
    api.messages.QEMUExtendedKeyEvent(wire, 0xffea, 0, 0xe038);
    assert.equal(wire.frames[0].readUInt32BE(8), 0xb8);
    if (profile === 'native') assert.throws(() => f.rfb.downstream(wire.frames[0]));
    else for (const frame of wire.frames) { f.rfb.downstream(frame); assert.deepEqual(f.up.at(-1), frame); }
    f.rfb.close();
  }
  const missing = fixture(); missing.rfb.downstream(encodingMessage([0,-258]));
  const key = socket(); official().messages.QEMUExtendedKeyEvent(key, 0x61, 1, 0x1e);
  assert.throws(() => missing.rfb.downstream(key.frames[0])); missing.rfb.close();
});

test('official ordinary Unicode keys and pointer press/releases preserve bytes without claiming guest input acceptance', () => {
  const f = fixture({ fragmented:true }), wire = socket(), api = official();
  api.messages.keyEvent(wire, 0x0100ac00, 1); api.messages.keyEvent(wire, 0x0100ac00, 0);
  api.messages.pointerEvent(wire, 1, 1, 1); api.messages.pointerEvent(wire, 1, 1, 0);
  for (const frame of wire.frames) { f.feed('downstream', frame); assert.deepEqual(f.up.at(-1), frame); }
  f.rfb.close();
});

// QEMU announces a new size the moment the guest changes it (a restart's
// boot screens), while the browser's last update request and mouse moves for
// the old size are still on their way.
for (const fragmented of [false, true]) test(`a screen that becomes smaller keeps the Console: what was sent for the old size reaches QEMU inside the new one (${fragmented ? 'bytewise' : 'coalesced'})`, () => {
  for (const profile of ['novnc', 'native']) {
    const f = fixture({ profile, fragmented, size: [1920, 1080] }), wire = socket(), api = official();
    f.feed('upstream', update(-223, 720, 400));
    assert.deepEqual([f.rfb.width, f.rfb.height], [720, 400]);
    api.messages.pointerEvent(wire, 1000, 500, 1);
    api.messages.fbUpdateRequest(wire, true, 0, 0, 1920, 1080);
    api.messages.fbUpdateRequest(wire, false, 600, 300, 400, 200);
    api.messages.fbUpdateRequest(wire, false, 800, 450, 100, 100);
    api.messages.pointerEvent(wire, 719, 399, 0);
    const sent = wire.frames.map(frame => Buffer.from(frame)), before = f.up.length;
    for (const frame of wire.frames) f.feed('downstream', frame);
    assert.deepEqual(wire.frames, sent, 'the browser\'s own bytes are not written over');
    const reached = f.up.slice(before), at = (bytes, ...offsets) => offsets.map(offset => offset === 1 ? bytes[1] : bytes.readUInt16BE(offset));
    assert.equal(reached.length, 5);
    assert.deepEqual(reached.map(bytes => bytes[0]), [5, 3, 3, 3, 5]);
    assert.deepEqual(at(reached[0], 1, 2, 4), [1, 719, 399], 'the press stays, at the nearest point of the new screen');
    assert.deepEqual(at(reached[1], 1, 2, 4, 6, 8), [1, 0, 0, 720, 400]);
    assert.deepEqual(at(reached[2], 1, 2, 4, 6, 8), [0, 600, 300, 120, 100]);
    assert.deepEqual(at(reached[3], 1, 2, 4, 6, 8), [0, 720, 400, 0, 0]);
    assert.deepEqual(reached[4], sent[4], 'what already fits passes unchanged');
    // Nothing this connection ever showed reaches that far: still refused.
    for (const bad of [[5, 1920, 0], [5, 0, 1080]]) {
      const g = fixture({ profile, fragmented, size: [1920, 1080] }), wrong = socket();
      g.feed('upstream', update(-223, 720, 400));
      api.messages.pointerEvent(wrong, bad[1], bad[2], 0);
      assert.throws(() => g.feed('downstream', wrong.frames[0]), e => e.code === 'console_protocol_error'); g.rfb.close();
    }
    for (const bad of [[1, 0, 1920, 1080], [0, 1, 1920, 1080]]) {
      const g = fixture({ profile, fragmented, size: [1920, 1080] }), wrong = socket();
      g.feed('upstream', update(-223, 720, 400));
      api.messages.fbUpdateRequest(wrong, true, bad[0], bad[1], bad[2], bad[3]);
      assert.throws(() => g.feed('downstream', wrong.frames[0]), e => e.code === 'console_protocol_error'); g.rfb.close();
    }
    // QEMU itself is still held to the size it announced.
    assert.throws(() => f.feed('upstream', update(0, 1920, 1080)), e => e.code === 'console_protocol_error');
    f.rfb.close();
    // Back at the old size, the same bytes pass unchanged again.
    const h = fixture({ profile, fragmented, size: [1920, 1080] }), again = socket();
    h.feed('upstream', Buffer.concat([update(-223, 720, 400), update(-223, 1920, 1080)]));
    api.messages.pointerEvent(again, 1919, 1079, 0); api.messages.fbUpdateRequest(again, true, 0, 0, 1920, 1080);
    const start = h.up.length; for (const frame of again.frames) h.feed('downstream', frame);
    assert.deepEqual(h.up.slice(start), again.frames); h.rfb.close();
    // A connection that began on the small boot screen, grew, then shrank again.
    const k = fixture({ profile, fragmented, size: [720, 400] }), late = socket();
    k.feed('upstream', Buffer.concat([update(-223, 1920, 1080), update(-223, 720, 400)]));
    for (const [x, y] of [[1000, 500], [720, 0], [0, 400]]) api.messages.pointerEvent(late, x, y, 0);
    const from = k.up.length; for (const frame of late.frames) k.feed('downstream', frame);
    assert.deepEqual(k.up.slice(from).map(bytes => at(bytes, 2, 4)), [[719, 399], [719, 0], [0, 399]]); k.rfb.close();
  }
});

for (const fragmented of [false,true]) test(`browser clipboard direction grants stay separate and text stays bounded (${fragmented ? 'bytewise' : 'coalesced'})`, () => {
  const text = Buffer.from([0x61,0xff,0x00]), client = cutText(text), host = cutText(text,false);
  for (const [toRemote,toLocal] of [[false,false],[true,false],[false,true],[true,true]]) {
    const f = fixture({ fragmented, clipboardPolicy:{ textToRemote:toRemote,textToLocal:toLocal } });
    const before = f.down.length; f.feed('upstream', Buffer.concat([host,Buffer.from([2])]));
    assert.deepEqual(Buffer.concat(f.down.slice(before)), toLocal ? Buffer.concat([host,Buffer.from([2])]) : Buffer.from([2]));
    if (toRemote) { f.feed('downstream',client); assert.deepEqual(f.up.at(-1),client); }
    else assert.throws(() => f.feed('downstream',client), e => e.code === 'console_clipboard_denied');
    f.rfb.close();
  }
  const native = fixture({ profile:'native',clipboardPolicy:{textToRemote:true,textToLocal:true} });
  assert.throws(() => native.rfb.downstream(client), e => e.code === 'console_clipboard_denied'); native.rfb.close();
  for (const side of ['upstream','downstream']) {
    const f = fixture({clipboardPolicy:{textToRemote:true,textToLocal:true}}), header = Buffer.alloc(8); header[0] = side === 'upstream' ? 3 : 6; header.writeUInt32BE(65537,4);
    assert.throws(() => f.rfb[side](header), e => e.code === 'console_limits_exceeded'); f.rfb.close();
  }
});
