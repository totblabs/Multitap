// The desktop's sound for the stand-in Host (host.mjs, PROBE_SOUND), as the real Host sends it over a change of the picture's size, and what
// was heard of it (run.mjs, `sizeSound`).
// The sound is a tone that rises from 500 to 3500 Hz in two seconds, again and again: the pitch says which moment of the desktop is heard, so
// a silence, a moment heard twice and a sound that comes later than before are all read from the recording alone.
import { createRequire } from 'node:module';

const RATE = 48000, FRAME = 480, LOOP = 2 * RATE, LOW = 500, HIGH = 3500;
// A change as the real Host made it on a Windows with a sound card (ms after the client's request; tools/windows-desktop-qa/size-sound.mjs):
// the stream.info of the new size, its first picture.
export const real = [[447, 467], [438, 455], [521, 545], [402, 431], [466, 484], [433, 452], [604, 630], [455, 473]];

export class DesktopSound {
  // keeps: as sound-over-size-v1 (the old stream's sound goes on until the new stream.info, the newest 40 ms of the new one wait for the first
  // picture). Otherwise as Hosts before it: the capture ends with the request and begins anew behind the first picture.
  // send(epoch, pts in microseconds, packet)
  constructor(keeps, send) {
    this.keeps = keeps; this.send = send; this.Opus = createRequire(process.env.PROBE_OPUS + '/')('opusscript');
    this.n = Math.floor(performance.now() / 10); this.phase = 0; this.epoch = 0; this.basis = 0; this.state = 'off'; this.held = []; this.packets = 0; this.shift = 0;
    setInterval(() => { for (const due = (performance.now() - this.shift) / 10; this.n + 1 <= due; this.n++) this.frame(); }, 2).unref();
  }
  // Windows loses so much of the captured sound, as it can while a display changes: the packets' numbers go on without a gap, their times and the
  // desktop's sound do not.
  lose(ms) { this.n += Math.floor(ms / 10); this.shift += ms % 10; if (this.shift >= 10) { this.shift -= 10; this.n++; } }
  // Microphone or speaker, a desktop's sound goes on whether a stream hears it or not.
  frame() {
    const pcm = Buffer.alloc(FRAME * 4);
    for (let i = 0; i < FRAME; i++) {
      const at = (this.n * FRAME + this.shift * 48 + i) % LOOP; this.phase = (this.phase + (LOW + (HIGH - LOW) * at / LOOP) / RATE) % 1;
      const v = Math.round(9000 * Math.sin(2 * Math.PI * this.phase)); pcm.writeInt16LE(v, i * 4); pcm.writeInt16LE(v, i * 4 + 2);
    }
    if (this.state === 'off') return;
    if (this.alone && !--this.alone) this.opus.encoderCTL(4046, 0);
    const packet = Buffer.concat([Buffer.alloc(2), this.opus.encode(pcm, FRAME)]); packet.writeUInt16LE(this.sequence++ & 0xffff, 0);
    const one = [this.epoch, BigInt(Math.max(0, Math.round((this.n * 10 + this.shift - this.basis) * 1000))), packet];
    if (this.state === 'waits') { this.held.push(one); if (this.held.length > 4) this.held.shift(); } else this.out(one);
  }
  out(one) { this.packets++; this.send(...one); }
  anew(epoch, basis) {
    this.opus?.delete(); this.opus = new this.Opus(RATE, 2, 2051); this.opus.encoderCTL(4002, 128000);
    // The first half second stands frame by frame (opus_audio.hpp, OPUS_SET_PREDICTION_DISABLED), since the same Host.
    this.alone = this.keeps ? 50 : 0; if (this.alone) this.opus.encoderCTL(4046, 1);
    this.epoch = epoch; this.basis = basis; this.sequence = 0; this.held = [];
  }
  // The client asks for another size.
  asked() { if (!this.keeps) this.state = 'off'; }
  // Right before the stream.info of a stream that began at `basis` (performance.now()).
  begins(epoch, basis) { if (this.keeps) { this.anew(epoch, basis); this.state = 'waits'; } else this.next = [epoch, basis]; }
  // Right behind its first picture.
  shown() {
    if (this.keeps) { if (this.state === 'waits') { this.state = 'on'; for (const one of this.held.splice(0)) this.out(one); } return; }
    const next = this.next; this.next = null; if (next) setTimeout(() => { if (!this.next) { this.anew(...next); this.state = 'on'; } }, 10);
  }
  ends() { this.state = 'off'; this.next = null; this.held = []; }
}

// What was heard. `sound`: 48 kHz, one channel, Int16Array; `from`: when its first sample came (Date.now()); `changes`: when the client asked.
export function heard(sound, from, changes) {
  const step = 48, level = [];                          // how loud each millisecond is
  for (let at = 0; at + step <= sound.length; at += step) { let sum = 0; for (let i = 0; i < step; i++) sum += sound[at + i] ** 2; level.push(Math.sqrt(sum / step)); }
  const loud = [...level].sort((a, b) => a - b)[Math.floor(level.length * 0.6)] ?? 0, quiet = loud * 0.12;
  // The tone's own zeros are never longer than half a millisecond; a silence counts from 4 ms on.
  const silences = []; let since = -1;
  for (let i = 0; i <= level.length; i++) { const no = i < level.length && level[i] < quiet; if (no && since < 0) since = i; if (!no && since >= 0) { if (i - since >= 4) silences.push([since, i - since]); since = -1; } }
  // Which moment of the tone is heard at each 5 ms, from its pitch over 16 ms (the crossings of zero between which whole waves lie).
  const moment = at => {
    const a = Math.max(0, (at - 8) * step), b = Math.min(sound.length - 1, (at + 8) * step); let first = -1, last = -1, waves = 0;
    for (let i = a; i < b; i++) if (sound[i] < 0 && sound[i + 1] >= 0) { const x = i + sound[i] / (sound[i] - sound[i + 1]); if (first < 0) first = x; else waves++; last = x; }
    for (let i = at - 8; i < at + 8; i++) if (!(level[i] >= quiet)) return null;
    return waves < 4 ? null : ((waves / (last - first) * RATE - LOW) / (HIGH - LOW)) * 2000;
  };
  // How late it is heard: the time now less the moment heard, as a place in the two seconds; the middle of what 120 ms say.
  const late = at => {
    const all = []; for (let i = at - 60; i <= at + 60; i += 5) { const m = moment(i); if (m !== null && m > 40 && m < 1960) all.push((((from + i - m) % 2000) + 2000) % 2000); }
    if (all.length < 12) return null; const turned = all.map(v => v - all[0]).map(v => v > 1000 ? v - 2000 : v < -1000 ? v + 2000 : v).sort((a, b) => a - b); return all[0] + turned[turned.length >> 1];
  };
  const apart = (a, b) => { if (a === null || b === null) return null; const d = ((a - b) % 2000 + 3000) % 2000 - 1000; return Math.round(d); };
  // The nearest place before or after where the pitch can be read.
  const near = (at, way) => { for (let i = 0; i < 400; i += 10) { const v = late(at + way * i); if (v !== null) return v; } return null; };
  const rows = changes.map((at, n) => {
    const begin = Math.round(at - from), end = Math.min(level.length, n + 1 < changes.length ? Math.round(changes[n + 1] - from) : begin + 4000);
    const mine = silences.filter(([s]) => s >= begin && s < Math.min(end, begin + 2500)), rest = silences.filter(([s]) => s >= begin + 2500 && s < end);
    const [s, ms] = mine.reduce((a, b) => b[1] > a[1] ? b : a, [null, 0]);
    const before = near(begin - 80, -1), after = near(Math.min(end - 80, begin + 2500), 1), behind = s === null ? null : near(s + ms + 70, 1);
    // Weak: under 60 % of the sound's level, as what an app makes up for packets it did not get fades away.
    let weak = 0; for (let i = Math.max(0, begin); i < Math.min(end, begin + 2500); i++) weak += level[i] < loud * 0.6;
    return { weakMs: weak, silentMs: mine.reduce((a, [, v]) => a + v, 0), longestMs: ms, times: mine.length, fromMs: s === null ? null : s - begin,
      // Right behind the longest silence, and when all has settled: how much later than before the change a moment is heard.
      // (As long as the silence: nothing was left out. Longer: something was heard twice.)
      laterAtOnceMs: apart(behind, before), twiceMs: s === null || apart(behind, before) === null ? 0 : Math.max(0, apart(behind, before) - ms), laterMs: apart(after, before), elsewhereMs: rest.reduce((a, [, v]) => a + v, 0) };
  });
  const middle = key => { const v = rows.map(r => r[key]).filter(x => x !== null).sort((a, b) => a - b); return v.length ? { median: v[v.length >> 1], least: v[0], most: v.at(-1) } : null; };
  const first = changes.length ? Math.round(changes[0] - from) : level.length, calm = silences.filter(([s]) => s < first);
  return { seconds: Math.round(level.length / 1000), level: Math.round(loud), changes: rows.length, silentMs: middle('silentMs'), weakMs: middle('weakMs'), longestMs: middle('longestMs'), laterAtOnceMs: middle('laterAtOnceMs'), twiceMs: middle('twiceMs'), laterMs: middle('laterMs'),
    // The machine's own gaps: before the first change, and between the changes.
    calm: { seconds: +(first / 1000).toFixed(1), silentMs: calm.reduce((a, [, v]) => a + v, 0), times: calm.length }, elsewhereMs: rows.reduce((a, r) => a + r.elsewhereMs, 0), rows };
}
