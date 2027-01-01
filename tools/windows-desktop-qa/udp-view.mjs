// What a viewer of viewer.mjs does beside the pictures to be as the apps are: the media over UDP (udp-media-v1: native/windows_video/udp_media.hpp,
// docs/remote-session-protocol.md), the lossless tiles (its pings say lt1-) and the automatic rate (stream.feedback). As small as a test at one machine
// needs it: what is lost is not asked for again, and the whole messages go to the stream as if they had come over the WebSocket.
import { createCipheriv, createDecipheriv, createHash, createHmac, createPublicKey, diffieHellman, generateKeyPairSync, hkdfSync } from 'node:crypto';
import { createSocket } from 'node:dgram';

const HEADER = 17, TAG = 16, spki = Buffer.from('302a300506032b656e032100', 'hex'), now = () => process.hrtime.bigint() / 1000n;
const proof = (type, label, id, ticket) => Buffer.concat([Buffer.of(type), id, createHmac('sha256', ticket).update(label).update(id).digest()]);

export class AppSide {
  constructor(stream, sessionId) {
    Object.assign(this, { stream, sessionId, pings: 0, arrivals: [], bytes: 0, since: now(), socket: null, counts: { bound: 0, pongs: 0, keyed: 0, datagrams: 0, messages: 0, refused: 0, feedbacks: 0 } });
    this.timers = [setInterval(() => this.ping(), 1000), setInterval(() => this.feedback(), 100)]; this.ping();
  }
  send(value) { if (this.stream.ws?.readyState === 1) this.stream.send(value); }
  ping() { this.send({ type: 'ping', id: `lt1-mk${++this.pings}` }); }
  // Every picture that came, over either path.
  came(data) { if (data[0] === 1 && data.length > 12) { this.bytes += data.length; this.epoch = data.readUInt16LE(2); if (this.arrivals.length < 64) this.arrivals.push([Number(data.readBigUInt64LE(4)), Number(now())]); } }
  feedback() {
    if (this.arrivals.length) { const at = now(); this.send({ type: 'stream.feedback', epoch: this.epoch, frames: this.arrivals, bytes: this.bytes, intervalUs: Number(at - this.since) }); this.arrivals = []; this.bytes = 0; this.since = at; }
    if (!this.sealer) return; const p = Buffer.alloc(34); p[0] = 2; p.writeUInt32BE(this.whole, 2); p.writeUInt32BE(this.received, 6); if (this.echo) { p.writeBigUInt64BE(this.echo, 14); p.writeUInt32BE(Number(now() - this.echoAt), 22); this.echo = null; } this.challenge?.copy(p, 26); this.seal(p); this.counts.feedbacks++;
    if (this.counts.feedbacks % 10 === 1) { const a = Buffer.alloc(8); a[0] = 8; a[3] = 1; this.seal(a); }
  }
  told(value) {
    if (value.type === 'udp.key' && this.pair) {
      const host = Buffer.from(value.publicKey, 'base64'), shared = diffieHellman({ privateKey: this.pair.privateKey, publicKey: createPublicKey({ key: Buffer.concat([spki, host]), format: 'der', type: 'spki' }) });
      const okm = Buffer.from(hkdfSync('sha256', shared, createHash('sha256').update(this.sessionId).digest(), Buffer.concat([Buffer.from('multitap-udp-media-v1'), this.ours, host]), 72));
      this.sealer = { key: okm.subarray(0, 32), salt: okm.subarray(64, 68) }; this.opener = { key: okm.subarray(32, 64), salt: okm.subarray(68, 72) }; this.counts.keyed++; return;
    }
    if (value.type !== 'udp.grant' || this.pair) return; // one leg is enough here
    this.leave(); this.id = Buffer.from(value.id, 'base64'); const ticket = Buffer.from(value.ticket, 'base64'), [relay] = value.relays, bind = proof(1, 'multitap-udp-bind-v1', this.id, ticket), ack = proof(2, 'multitap-udp-ack-v1', this.id, ticket);
    Object.assign(this, { sequence: 0n, whole: 0, received: 0, parts: new Map(), sealer: null, opener: null, challenge: null, echo: null }); let pongs = 0, sent = 0;
    const socket = this.socket = createSocket({ type: 'udp4', recvBufferSize: 4 << 20 }); this.out = d => { try { socket.send(d, relay.port, relay.host); } catch { /* closed */ } }; socket.on('error', () => {});
    socket.on('message', d => {
      if (d.equals(ack)) { if (!this.counts.bound++) this.pinging = setInterval(() => { if (sent++ >= 25) return clearInterval(this.pinging); const p = Buffer.alloc(25); p[0] = 3; this.id.copy(p, 1); p[9] = 1; p.writeUInt32BE(sent, 10); this.out(p); }, 200); clearInterval(this.binding); }
      else if (d[0] === 3 && d.length === 25 && d[9] === 2) { this.counts.pongs++; if (++pongs === 3 && !this.pair) { this.pair = generateKeyPairSync('x25519'); this.ours = this.pair.publicKey.export({ type: 'spki', format: 'der' }).subarray(-32); this.send({ type: 'udp.key', protocol: 'udp-media-v1', publicKey: this.ours.toString('base64') }); } }
      else if (d[0] === 3 && d.length > HEADER + TAG) this.open(d); });
    this.binding = setInterval(() => this.out(bind), 200); this.out(bind);
  }
  seal(plain) {
    const head = Buffer.alloc(HEADER); head[0] = 3; this.id.copy(head, 1); head.writeBigUInt64BE(++this.sequence, 9);
    const c = createCipheriv('aes-256-gcm', this.sealer.key, Buffer.concat([this.sealer.salt, head.subarray(9)])); c.setAAD(head); this.out(Buffer.concat([head, c.update(plain), c.final(), c.getAuthTag()]));
  }
  open(d) {
    if (!this.opener) return; const c = createDecipheriv('aes-256-gcm', this.opener.key, Buffer.concat([this.opener.salt, d.subarray(9, HEADER)])); c.setAAD(d.subarray(0, HEADER)); c.setAuthTag(d.subarray(-TAG));
    let p; try { p = Buffer.concat([c.update(d.subarray(HEADER, -TAG)), c.final()]); } catch { this.counts.refused++; return; } this.counts.datagrams++;
    if (p[0] === 5 && p.length === 26) { this.received++; this.echo = p.readBigUInt64BE(6); this.echoAt = now(); this.challenge = Buffer.from(p.subarray(14, 22)); return; }
    if (p[0] === 7) { this.received++; return; } if (p[0] !== 1 || p.length <= 10) return; this.received++;
    const sound = p[1] === 1, id = p.readUInt32BE(2), n = p.readUInt16BE(6), count = p.readUInt16BE(8), key = (sound ? 's' : 'v') + id, its = this.parts.get(key) ?? { count, left: count, list: [] }; if (its.list[n]) return; its.list[n] = p.subarray(10); if (--its.left < 0) return; this.parts.set(key, its.left ? its : { left: 0, list: [] }); if (this.parts.size > 400) this.parts.delete(this.parts.keys().next().value); if (its.left) return; if (!sound && id > this.whole) this.whole = id; this.counts.messages++; this.stream.media(Buffer.concat(its.list));
  }
  leave() { clearInterval(this.binding); clearInterval(this.pinging); try { this.socket?.close(); } catch { /* closed */ } this.socket = null; }
  close() { for (const t of this.timers) clearInterval(t); this.leave(); this.sealer = this.opener = null; }
}
