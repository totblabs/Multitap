// A second desktop for the drags from one desktop's window into another's (drags.ps1, desktop-drag-v1): a stand-in Host on the same
// server, whose picture is one plain grey in whatever size the app asks for. Its files are the real protocol's: what is dropped on it
// is read to the end and kept as length and SHA-256 (clipboard-host.mjs), and a drag out of it carries the files it is told to have.
import { createRequire } from 'node:module';
import { ClipboardHost } from '../android-device-qa/clipboard-host.mjs';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');

// H.264 without an encoder: a picture whose every macroblock is predicted from nothing (mid grey) and has no difference to it.
class Bits {
  bits = '';
  u(value, count) { this.bits += value.toString(2).padStart(count, '0'); return this; }
  ue(value) { const code = (value + 1).toString(2); this.bits += '0'.repeat(code.length - 1) + code; return this; }
  // The stop bit, whole bytes, and no start code inside.
  unit(head) {
    const all = this.bits + '1', bytes = [head], out = []; for (let i = 0; i < all.length; i += 8) bytes.push(parseInt(all.slice(i, i + 8).padEnd(8, '0'), 2));
    let zeros = 0; for (const byte of bytes) { if (zeros >= 2 && byte <= 3) { out.push(3); zeros = 0; } out.push(byte); zeros = byte ? 0 : zeros + 1; }
    return Buffer.from([0, 0, 0, 1, ...out]);
  }
}
export function greyPicture(width, height, nth = 0) {
  const across = Math.ceil(width / 16), down = Math.ceil(height / 16), right = (across * 16 - width) / 2, bottom = (down * 16 - height) / 2;
  // Baseline, level 4.2, every picture a key picture and shown as it comes.
  const sps = new Bits().u(66, 8).u(0xc0, 8).u(42, 8).ue(0).ue(0).ue(2).ue(1).u(0, 1).ue(across - 1).ue(down - 1).u(1, 1).u(1, 1);
  if (right || bottom) sps.u(1, 1).ue(0).ue(right).ue(0).ue(bottom); else sps.u(0, 1); sps.u(0, 1);
  const pps = new Bits().ue(0).ue(0).u(0, 1).u(0, 1).ue(0).ue(0).ue(0).u(0, 1).u(0, 2).ue(0).ue(0).ue(0).u(0, 1).u(0, 1).u(0, 1);
  const slice = new Bits().ue(0).ue(7).ue(0).u(0, 4).ue(nth % 2).u(0, 1).u(0, 1).ue(0);
  // One macroblock: Intra 16x16 from the mean without a difference, colour from the mean, the same quantiser, no DC level: 00100 1 1 1.
  slice.bits += '00100111'.repeat(across * down);
  return Buffer.concat([Buffer.from([0, 0, 0, 1, 9, 0x10]), sps.unit(0x67), pps.unit(0x68), slice.unit(0x65)]);
}

export class SecondDesktop {
  constructor({ port, token, machineUuid, say }) {
    Object.assign(this, { port, token, machineUuid, say, drops: [], ends: [], files: [], inputs: {}, epoch: 0, sent: 0, began: 0 });
    this.capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true, dynamicResolution: true, viewportProvisioning: true, resizeProtocol: 'epoch-v1',
      initialViewportProtocol: 'epoch-v1', viewportEncoderLimitsProtocol: 'separate-v1', streamSizeProtocol: 'stream-size-v2', resizeAcceptProtocol: 'resize-accept-v1', keyFrameProtocol: 'keyframe-v1', clipboard: true, clipboardSync: true, hostChannelResumeProtocol: 'channel-resume-v1',
      monitors: [{ id: '0', width: 1920, height: 1080, primary: true, modes: [{ width: 1920, height: 1080, refreshRate: 60 }] }] };
    this.dial();
  }
  dial() {
    const ws = this.ws = new WebSocket(`ws://127.0.0.1:${this.port}/api/v1/hosts/channel`, { perMessageDeflate: false, headers: { Authorization: 'Host ' + this.token, 'X-Multitap-Host-Protocol': 'capabilities-v1', 'X-Multitap-Host-Machine': this.machineUuid } });
    ws.on('open', () => { this.send({ type: 'host.capabilities', capabilities: this.capabilities }); this.beat = setInterval(() => this.send({ type: 'host.heartbeat', capabilities: this.capabilities }), 10_000); });
    ws.on('error', error => this.say('second desktop', error.message));
    ws.on('close', code => { this.say('second desktop closed', code); clearInterval(this.beat); this.stop(); });
    ws.on('message', (data, binary) => { if (!binary) this.received(JSON.parse(data.toString())); });
  }
  send(message) { if (this.ws.readyState === 1) this.ws.send(JSON.stringify(message)); }
  stop() { clearInterval(this.timer); this.timer = null; this.clipboard?.close(); this.clipboard = null; }
  picture() {
    if (this.ws.readyState !== 1) return;
    const data = greyPicture(this.width, this.height, this.sent), b = Buffer.alloc(12 + data.length); b[0] = 1; b[1] = 1; b.writeUInt16LE(this.epoch, 2); b.writeBigUInt64LE(BigInt(Math.round((performance.now() - this.began) * 1000)), 4); data.copy(b, 12); this.ws.send(b); this.sent++;
  }
  show(wanted, limits = {}) {
    clearInterval(this.timer); const { width: w, height: h, requestId, resizeId } = wanted, scale = Math.min(1, (limits.maxWidth ?? w) / w, (limits.maxHeight ?? h) / h, Math.sqrt((limits.maxPixels ?? Infinity) / (w * h)));
    this.width = Math.floor(w * scale / 2) * 2; this.height = Math.floor(h * scale / 2) * 2; this.epoch = wanted.epoch ?? 0; this.began = performance.now();
    this.capabilities.monitors[0] = { id: '0', width: w, height: h, primary: true, modes: [{ width: w, height: h, refreshRate: 60 }] };
    this.send({ type: 'stream.info', sessionId: this.sessionId, ...(resizeId ? { requestId, resizeId, epoch: this.epoch } : {}), codec: 'h264', width: this.width, height: this.height, sourceWidth: w, sourceHeight: h, fpsTarget: wanted.fps ?? 30, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } });
    this.picture(); this.timer = setInterval(() => this.picture(), 100);
  }
  received(m) {
    if (/\.ack$/.test(m.type) || m.type === 'stream.decoder' || m.type === 'stream.feedback') return;
    if (m.type === 'input') { const e = m.event ?? 'none'; this.inputs[e] = (this.inputs[e] ?? 0) + 1; return; }
    if (m.type === 'ping') { this.send({ type: 'pong', id: m.id }); return; }
    this.say('second desktop got', m.type);
    if (m.type === 'session.start') {
      this.stop(); this.sessionId = m.sessionId; const own = m.decoderLimits ?? {}; this.box = { ...own, maxWidth: Math.min(m.width, own.maxWidth ?? Infinity), maxHeight: Math.min(m.height, own.maxHeight ?? Infinity) };
      if (m.clipboardUrl) this.clipboard = new ClipboardHost(`ws://127.0.0.1:${this.port}${new URL(m.clipboardUrl).pathname}`, this.token, (...a) => this.say('second desktop:', ...a), this.drops, () => [], { dragged: () => this.files, ends: this.ends });
      this.show(m.initialViewport ?? { width: 1280, height: 720, fps: m.fps }, this.box);
    } else if (m.type === 'stream.resize') {
      if (m.resizeAcceptProtocol) this.send({ type: 'stream.resize.accepted', sessionId: this.sessionId, requestId: m.requestId, resizeId: m.resizeId, epoch: m.epoch }); this.show(m, m.decoderLimits ?? this.box);
    } else if (m.type === 'stream.keyframe') this.picture(); else if (m.type === 'session.stop') this.stop();
  }
}
