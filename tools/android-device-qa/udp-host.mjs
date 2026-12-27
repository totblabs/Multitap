// The Host's side of udp-media-v1 (docs/remote-session-protocol.md "UDP media", native/windows_video/udp_media.hpp),
// as small as a test needs it: binds at the relay, answers the client's probe, agrees on keys, sends video
// messages in sealed fragments, sends a lost fragment again when asked. No rate control, no parity.
import { createCipheriv, createDecipheriv, createHash, createHmac, createPublicKey, diffieHellman, generateKeyPairSync, hkdfSync, randomBytes } from 'node:crypto';
import { createSocket } from 'node:dgram';

const HEADER = 17, TAG = 16, FRAGMENT = 1200 - HEADER - TAG - 10, KEPT = 256;
const proof = (type, label, id, ticket) => Buffer.concat([Buffer.of(type), id, createHmac('sha256', ticket).update(label).update(id).digest()]);
const spki = Buffer.from('302a300506032b656e032100', 'hex');
const micros = () => process.hrtime.bigint() / 1000n;

export class UdpHost {
  // events: key() a key frame is wanted, ready() media can go.
  constructor(sessionId, send, events) {
    Object.assign(this, { sessionId, send, events, socket: null, sealer: null, sequence: 0n, message: 0, sound: 0, kept: new Map(), stats: { bound: false, probes: 0, keyed: false, messages: 0, datagrams: 0, nacks: 0, repairs: 0, keyframes: 0, feedbacks: 0, refused: 0 } });
  }
  grant({ relays, id, ticket }) {
    this.close();
    this.id = Buffer.from(id, 'base64'); ticket = Buffer.from(ticket, 'base64');
    const [relay] = relays, bind = proof(1, 'multitap-udp-bind-v1', this.id, ticket), ack = proof(2, 'multitap-udp-ack-v1', this.id, ticket);
    this.out = d => { this.stats.datagrams++; this.socket.send(d, relay.port, relay.host); };
    this.socket = createSocket('udp4');
    this.socket.on('error', () => {});
    this.socket.on('message', d => {
      if (d.equals(ack)) { this.stats.bound = true; clearInterval(this.binding); }
      else if (d[0] === 3 && d.length === 25 && d[9] === 1) { const pong = Buffer.from(d); this.id.copy(pong, 1); pong[9] = 2; this.stats.probes++; this.out(pong); }
      else if (d[0] === 3 && d.length > HEADER + TAG) this.open(d);
    });
    this.binding = setInterval(() => this.out(bind), 200); this.out(bind);
    this.tails = setInterval(() => { if (this.sealer) this.tail(); }, 100);
  }
  // The client's key came: answer with ours, and media may go.
  key({ publicKey }) {
    if (!this.id) return;
    const theirs = Buffer.from(publicKey, 'base64'), pair = generateKeyPairSync('x25519');
    const ours = pair.publicKey.export({ type: 'spki', format: 'der' }).subarray(-32);
    const shared = diffieHellman({ privateKey: pair.privateKey, publicKey: createPublicKey({ key: Buffer.concat([spki, theirs]), format: 'der', type: 'spki' }) });
    const salt = createHash('sha256').update(this.sessionId).digest();
    const okm = Buffer.from(hkdfSync('sha256', shared, salt, Buffer.concat([Buffer.from('multitap-udp-media-v1'), theirs, ours]), 72));
    this.opener = { key: okm.subarray(0, 32), salt: okm.subarray(64, 68) }; this.sealer = { key: okm.subarray(32, 64), salt: okm.subarray(68, 72) };
    this.challenge = randomBytes(8); this.stats.keyed = true;
    this.send({ type: 'udp.key', protocol: 'udp-media-v1', publicKey: ours.toString('base64'), sessionId: this.sessionId });
    setTimeout(() => this.events.ready(), 100);
  }
  seal(plain) {
    const head = Buffer.alloc(HEADER); head[0] = 3; this.id.copy(head, 1); head.writeBigUInt64BE(++this.sequence, 9);
    const c = createCipheriv('aes-256-gcm', this.sealer.key, Buffer.concat([this.sealer.salt, head.subarray(9)])); c.setAAD(head);
    this.out(Buffer.concat([head, c.update(plain), c.final(), c.getAuthTag()]));
  }
  open(d) {
    if (!this.opener) return;
    const c = createDecipheriv('aes-256-gcm', this.opener.key, Buffer.concat([this.opener.salt, d.subarray(9, HEADER)])); c.setAAD(d.subarray(0, HEADER)); c.setAuthTag(d.subarray(-TAG));
    let p; try { p = Buffer.concat([c.update(d.subarray(HEADER, -TAG)), c.final()]); } catch { this.stats.refused++; return; }
    if (p[0] === 2) this.stats.feedbacks++;
    else if (p[0] === 4) { this.stats.keyframes++; this.events.key(); }
    else if (p[0] === 3) {
      this.stats.nacks++;
      for (let at = 2; at + 8 <= p.length; at += 8) {
        const id = p.readUInt32BE(at), from = p.readUInt16BE(at + 4), count = p.readUInt16BE(at + 6), parts = this.kept.get(id);
        for (let n = from; parts && n < Math.min(parts.length, from + count); n++) { this.stats.repairs++; this.seal(parts[n]); }
      }
    }
  }
  // One whole media message (the WebSocket's own bytes). Sound is a class of its own with its own numbers, and what is lost of it is
  // never asked for: the app takes no sound that comes as a picture.
  media(bytes) {
    const sound = bytes[0] === 2, id = sound ? ++this.sound : ++this.message, count = Math.ceil(bytes.length / FRAGMENT), parts = [];
    for (let n = 0; n < count; n++) {
      const head = Buffer.alloc(10); head[0] = 1; head[1] = sound ? 1 : 0; head.writeUInt32BE(id, 2); head.writeUInt16BE(n, 6); head.writeUInt16BE(count, 8);
      parts.push(Buffer.concat([head, bytes.subarray(n * FRAGMENT, (n + 1) * FRAGMENT)]));
    }
    if (!sound) { this.kept.set(id, parts); this.kept.delete(id - KEPT); } this.stats.messages++;
    for (const part of parts) this.seal(part);
    if (!sound) setTimeout(() => { if (this.sealer && this.message === id) this.tail(); }, 5);
  }
  tail() {
    const p = Buffer.alloc(26); p[0] = 5; p.writeUInt32BE(this.message, 2); p.writeBigUInt64BE(micros(), 6); this.challenge.copy(p, 14); p.writeUInt32BE(5000, 22); this.seal(p);
  }
  close() { clearInterval(this.binding); clearInterval(this.tails); try { this.socket?.close(); } catch { /* closed */ } this.socket = this.sealer = this.opener = null; }
}
