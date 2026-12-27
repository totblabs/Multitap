// A bad line between the app and the server, for the tests (server.mjs): loss, delay, a narrow link with a short queue,
// pauses of a wireless network, no network at all for some minutes. Both ways, and UDP and TCP share the link as they do in a house. The Host's own
// connection goes past it: a real one is on the server's wired network.
import { createSocket } from 'node:dgram';
import { connect, createServer } from 'node:net';

// delayMs: one way. mbps: the link, with a queue of queueMs. lossPct: per datagram, at random. pause: every so many
// seconds nothing passes for so many ms; what waits leaves at once afterwards, up to holdKB.
export const lines = {
  clean: {},
  far: { delayMs: 40, jitterMs: 4 },
  lossy: { delayMs: 12, jitterMs: 3, lossPct: 2 },
  narrow: { delayMs: 10, mbps: 8, queueMs: 80 },
  wireless: { delayMs: 3, jitterMs: 3, lossPct: 0.2, pauseEverySec: 12, pauseMs: 400, holdKB: 400 },
  phone: { delayMs: 35, jitterMs: 12, lossPct: 1, mbps: 12, queueMs: 150 },
};

const now = () => performance.now();
// One way of the line. It keeps the order, as nearly every network does.
class Way {
  constructor(line, random) { Object.assign(this, { line, random, free: 0, last: 0, waiting: [], counts: { passed: 0, lost: 0, full: 0, bytes: 0 } }); }
  // `solid`: part of a TCP connection. It is never lost, only late: the loss costs the round trip of the repair.
  push(size, solid, deliver) {
    const p = this.line.profile, at = now(); let out = Math.max(at, this.free);
    if (this.line.back > at) { if (!solid) { this.counts.lost++; return; } out = Math.max(out, this.line.back); }
    if (p.pauseEverySec) {
      const every = p.pauseEverySec * 1000, into = ((out - this.line.began) % every + every) % every;
      if (into < p.pauseMs) { out += p.pauseMs - into; if (!solid && this.waiting.reduce((n, w) => n + w.size, 0) > (p.holdKB ?? 1e9) * 1000) { this.counts.full++; return; } }
    }
    if (p.mbps) {
      if (!solid && out - at > (p.queueMs ?? 100)) { this.counts.full++; return; }
      this.free = out + size * 8 / (p.mbps * 1000); out = this.free;
    }
    if (p.lossPct && this.random() * 100 < p.lossPct * (solid ? Math.ceil(size / 1400) : 1)) { if (!solid) { this.counts.lost++; return; } out += 2 * (p.delayMs ?? 0) + 30; }
    out += (p.delayMs ?? 0) + (p.jitterMs ? this.random() * p.jitterMs : 0);
    this.last = out = Math.max(out, this.last); this.counts.passed++; this.counts.bytes += size;
    this.waiting.push({ out, size, deliver }); this.line.wake();
  }
  // What is due. When the next is, or Infinity.
  run(at) { while (this.waiting.length && this.waiting[0].out <= at) this.waiting.shift().deliver(); return this.waiting[0]?.out ?? Infinity; }
}

export class Line {
  // random: 0 to 1, given so that a run can be repeated.
  constructor(random = Math.random) { this.profile = lines.clean; this.name = 'clean'; this.began = now(); this.back = 0; this.down = new Way(this, random); this.up = new Way(this, random); this.turning = false; }
  use(name) { if (!Object.hasOwn(lines, name)) throw Error(`no line ${name}`); this.profile = lines[name]; this.name = name; this.began = now() + 2000; for (const way of [this.down, this.up]) way.counts = { passed: 0, lost: 0, full: 0, bytes: 0 }; }
  // No network for so long, as behind a router that starts again: datagrams are lost, and nobody is told that a connection
  // is over or that a new one is wanted. What is still waited for then gets through once the network is back.
  away(ms) { this.back = now() + ms; }
  later(act) { const ms = this.back - now(); if (ms > 0) setTimeout(() => this.later(act), ms); else act(); }
  state() { return { name: this.name, down: this.down.counts, up: this.up.counts }; }
  // Windows gives a timer 15 ms or so, too coarse for a line of 3 ms: while something waits for less than that, the loop turns.
  wake() {
    if (this.turning) return; this.turning = true;
    const turn = () => { const next = Math.min(this.down.run(now()), this.up.run(now())); if (next === Infinity) { this.turning = false; return; } if (next - now() > 35) setTimeout(turn, 15); else setImmediate(turn); };
    setImmediate(turn);
  }
  // Datagrams that come to `port` go on to `target`, each sender from a socket of its own, and back.
  udp(port, target) {
    const front = createSocket('udp4'), backs = new Map(); front.on('error', () => {});
    front.on('message', (bytes, from) => {
      const key = `${from.address}:${from.port}`; let back = backs.get(key);
      if (!back) { back = createSocket('udp4'); back.on('error', () => {}); back.on('message', answer => this.down.push(answer.length + 28, false, () => front.send(answer, from.port, from.address))); backs.set(key, back); }
      this.up.push(bytes.length + 28, false, () => back.send(bytes, target, '127.0.0.1'));
    });
    front.bind(port, '127.0.0.1'); return front;
  }
  // Connections to `port` go on to `target`. `past(firstLine)`: this one does not use the line.
  tcp(port, target, past = () => false) {
    const first = bytes => bytes.subarray(0, 300).toString('latin1').split('\r\n')[0];
    const join = client => {
      const server = connect(target, '127.0.0.1'); client.setNoDelay(true); server.setNoDelay(true); let direct = null;
      const later = act => { if (direct) act(); else this.later(act); }, close = () => later(() => { client.destroy(); server.destroy(); });
      const carry = (from, to, way) => {
        from.on('data', bytes => {
          direct ??= past(first(bytes));
          if (direct) { to.write(bytes); return; }
          for (let at = 0; at < bytes.length; at += 16384) { const part = bytes.subarray(at, at + 16384); way.push(part.length + 40 * Math.ceil(part.length / 1400), true, () => { if (!to.destroyed) to.write(part); }); }
          // A slow link slows its sender: no more is read while much waits.
          if (way.waiting.length > 64) { from.pause(); const again = () => way.waiting.length < 32 || from.destroyed ? from.resume() : setTimeout(again, 5); setTimeout(again, 5); }
        });
        from.on('end', () => direct ? to.end() : way.push(40, true, () => to.end())); from.on('error', close);
        // Cut off, not ended: at once, as the test does it.
        from.on('close', failed => { if (failed || from.destroyed && !from.readableEnded) later(() => to.destroy()); });
      };
      carry(client, server, this.up); carry(server, client, this.down);
    };
    // Asked for while the network is away: silence until it is back, and then only if somebody still waits for it.
    const hold = client => {
      const held = []; let over = false, going = false; const end = () => { over = true; client.destroy(); };
      const go = () => { if (over || going) return; going = true; client.pause(); client.off('data', keep); client.off('end', end); client.off('error', end); if (held.length) client.unshift(Buffer.concat(held)); join(client); client.resume(); };
      const keep = bytes => { held.push(bytes); if (past(first(held[0]))) setImmediate(go); };
      client.on('data', keep); client.on('end', end); client.on('error', end); this.later(go);
    };
    return createServer(client => this.back > now() ? hold(client) : join(client)).listen(port, '127.0.0.1');
  }
}
// A small generator with a seed (mulberry32).
export const seeded = seed => () => { seed = seed + 0x6D2B79F5 | 0; let t = Math.imul(seed ^ seed >>> 15, 1 | seed); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296; };
