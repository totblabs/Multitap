// What a viewer heard: the stream's sound packets laid out by their own times, and in them the 440 Hz tone that sound.cs plays at the desktop: pitch, level,
// length, every hole, every place where the tone jumps, and how late the packets came. Pure but for decode(), which needs ffmpeg for Opus. (sound.test.mjs)
import { spawnSync } from 'node:child_process';

const RATE = 48_000, LAG = 27; // 27 samples are a quarter of a 440 Hz wave: a sample and the one so far behind it give the wave's height
// A kind-2 message of the stream: when it came, the time of its first sample (us since the capture began) and what it carries. One of a stream with a
// window for each monitor has a longer head (TVT1).
export const packet = (at, data) => { const tracks = data.toString('latin1', 0, 4) === 'TVT1'; return { at, pts: Number(data.readBigUInt64LE(tracks ? 16 : 4)), body: Buffer.from(data.subarray(tracks ? 28 : 12)) }; };

const crcs = Uint32Array.from({ length: 256 }, (_, n) => { let r = n << 24; for (let i = 0; i < 8; i++) r = r & 0x80000000 ? (r << 1) ^ 0x04c11db7 : r << 1; return r >>> 0; });
function page(body, flags, granule, number) {
  const laces = []; for (let left = body.length; ; left -= 255) { laces.push(Math.min(left, 255)); if (left < 255) break; }
  const head = Buffer.alloc(27 + laces.length); head.write('OggS', 0, 'latin1'); head[5] = flags; head.writeBigUInt64LE(BigInt(granule), 6); head.writeUInt32LE(1, 14); head.writeUInt32LE(number, 18); head[26] = laces.length; head.set(laces, 27);
  const whole = Buffer.concat([head, body]); let crc = 0; for (const b of whole) crc = ((crc << 8) ^ crcs[(crc >>> 24) ^ b]) >>> 0; whole.writeUInt32LE(crc, 22); return whole;
}
// 10 ms each (audio-opus-v1), the sequence number in front of each.
export function ogg(packets) {
  const head = Buffer.from('OpusHead\x01\x02\0\0\x80\xbb\0\0\0\0\0', 'latin1'), tags = Buffer.from('OpusTags\x02\0\0\0qa\0\0\0\0', 'latin1');
  return Buffer.concat([page(head, 2, 0, 0), page(tags, 0, 0, 1), ...packets.map((p, n) => page(p.body.subarray(2), n === packets.length - 1 ? 4 : 0, (n + 1) * 480, n + 2))]);
}
// Gives each packet its samples (`pcm`, Int16 left and right). `opus`: as stream.info says.
export function decode(packets, opus) {
  const samples = b => new Int16Array(b.buffer.slice(b.byteOffset, b.byteOffset + b.length)); if (!opus) return packets.map(p => ({ ...p, pcm: samples(p.body) })); if (!packets.length) return [];
  const numbers = packets.map(p => p.body.readUInt16LE(0)), missing = numbers.slice(1).reduce((sum, n, i) => { const lost = (n - numbers[i] - 1) & 0xffff; return sum + (lost < 0x8000 ? lost : 0); }, 0); // a stream at a new size counts from 0 again
  const run = spawnSync(process.env.FFMPEG || 'ffmpeg', ['-v', 'error', '-f', 'ogg', '-i', 'pipe:0', '-f', 's16le', '-ar', '48000', '-ac', '2', 'pipe:1'], { input: ogg(packets), maxBuffer: 1 << 30, windowsHide: true });
  if (run.error || run.status !== 0) throw Error(`ffmpeg: ${run.error ?? String(run.stderr).slice(0, 300)}`); if (run.stdout.length !== packets.length * 1920) throw Error(`${packets.length} Opus packets gave ${run.stdout.length / 1920} packets of sound: ${String(run.stderr).slice(0, 300)}`);
  return Object.assign(packets.map((p, n) => ({ ...p, pcm: samples(run.stdout.subarray(n * 1920, (n + 1) * 1920)) })), { missing });
}

const middle = list => { const v = [...list].sort((a, b) => a - b); return v.length ? v[v.length >> 1] : NaN; }, at = (v, share) => v[Math.min(v.length - 1, Math.floor(v.length * share))], round = (v, n = 1) => +Number(v).toFixed(n);
const ms = samples => samples * 1000 / RATE;
// Where the stream's time runs ahead and comes back within 0.1 s of sound: [{ n, ms, back, to }] of the packets n to `to`. Windows gave the sound late and caught up, and the Host's clock of the stream started anew
// twice; the samples themselves go on, and an app plays them one after another (53109006726, speaker-vm: +26.7 and -21.1 ms three packets later, every sample of a minute there). packets: [{ pts, samples }].
export function takenBack(packets) {
  const out = []; let end = packets.length ? packets[0].pts : 0; const steps = packets.map(p => { const gap = (p.pts - end) / 1000; end = p.pts + p.samples * 1e6 / RATE; return gap; });
  for (let n = 1; n < packets.length; n++) { if (steps[n] <= 1) continue; let back = 0, to = 0, held = 0; for (let k = n + 1; k < packets.length && (held += packets[k - 1].samples) <= RATE / 10 && steps[k] <= 1; k++) if (steps[k] < -1) { back -= steps[k]; to = k; } if (back >= steps[n] / 2) out.push({ n, ms: round(steps[n]), back: round(back), to }); }
  return out;
}
// Whether the tone runs on through the packets n to `to` as if nothing had been left out: the phase of 440 Hz in each 10 ms against the 10 ms before. null: there is no tone to judge by. A loss of whole waves
// (2.27 ms each) is not seen by it.
export function runsOn(packets, n, to) {
  const from = Math.max(0, n - 1), until = Math.min(packets.length, to + 2), all = []; for (let k = from; k < until; k++) for (let i = 0; i < packets[k].pcm.length; i += 2) all.push(packets[k].pcm[i] / 32768); const size = 480, w = 2 * Math.PI * 440 / RATE; let was = null;
  if (all.length < 3 * size) return null;
  for (let i = 0; i + size <= all.length; i += size) { let cc = 0, ss = 0, cs = 0, xc = 0, xs = 0, xx = 0; for (let k = 0; k < size; k++) { const c = Math.cos(w * (i + k)), s = Math.sin(w * (i + k)), x = all[i + k]; cc += c * c; ss += s * s; cs += c * s; xc += x * c; xs += x * s; xx += x * x; }
    const d = cc * ss - cs * cs, a = (xc * ss - xs * cs) / d, b = (xs * cc - xc * cs) / d, height = Math.hypot(a, b), phase = Math.atan2(-b, a); if (height < 0.003) return null; if (Math.sqrt(Math.max(0, xx - a * xc - b * xs) / size) > height / 10) return false;
    if (was !== null) { const turn = phase - was; if (Math.abs(turn - 2 * Math.PI * Math.round(turn / (2 * Math.PI))) > 0.1) return false; } was = phase; }
  return true;
}
// packets: [{ at, pts, pcm }]. `from`: the moment the viewer asked for the connection, in the same clock as `at`.
export function measure(packets, { from = null } = {}) {
  const heard = { packets: packets.length, ...(packets.missing ? { missing: packets.missing } : {}), tone: false }; if (!packets.length) return heard; if (from !== null) heard.firstPacketMs = Math.round(packets[0].at - from);
  // Each packet begins where the one before it ended, or later: then nothing was sent for that long. Its time may be off by less than a millisecond.
  // Time that ran ahead and came back is no pause where the tone runs on through it: told as `late`, with how far it was ahead.
  const late_ = new Map(takenBack(packets.map(p => ({ pts: p.pts, samples: p.pcm.length / 2 }))).filter(t => runsOn(packets, t.n, t.to)).map(t => [t.n, t]));
  // Time that goes back by more than 0.1 s is a stream that began anew (another size). Its time says nothing of how long the sound was away, so what came says it: when the samples came against how many they are,
  // half a second before and after (53114290136: 0.45 to 0.65 s at each size, where the times alone showed two silences of 31 ms).
  let sent = 0; const off = packets.map(p => { const v = p.at - ms(sent); sent += p.pcm.length / 2; return v; }), away = n => { const v = middle(off.slice(n + 10, n + 60)) - middle(off.slice(Math.max(0, n - 60), Math.max(1, n - 10))); return v > 5 ? Math.round(v * RATE / 1000) : 0; }, anew = [];
  let length = 0, end = packets[0].pts, silent = 0, back = 0; const places = packets.map((p, n) => { let gap = late_.has(n) ? 0 : Math.round((p.pts - end) * RATE / 1e6); if (gap < -RATE / 10) { back++; gap = away(n); anew.push({ n, place: length, ms: round(ms(gap)) }); } if (gap > 48) { length += gap; silent++; } else if (gap < -48) back++; const place = length; length += p.pcm.length / 2; end = p.pts + p.pcm.length / 2 * 1e6 / RATE; return place; });
  heard.pauses = silent; if (back) heard.backwards = back;
  const left = new Float32Array(length), right = new Float32Array(length); packets.forEach((p, n) => { for (let i = 0, o = places[n]; i < p.pcm.length; i += 2, o++) { left[o] = p.pcm[i] / 32768; right[o] = p.pcm[i + 1] / 32768; } });
  const height = new Float32Array(length); for (let i = 0; i < length; i++) height[i] = Math.hypot(left[i], i + LAG < length ? left[i + LAG] : 0);
  // The level of what is not silence; a tone of a tenth of it is no tone.
  const loud = []; for (let i = 0; i < length; i += 48) if (height[i] > 0.003) loud.push(height[i]); if (loud.length < 50) return heard; const level = middle(loud), half = level / 2;
  let first = 0, last = length - 1; while (first < length && height[first] < half) first++; while (last > first && height[last] < half) last--; first = Math.min(last, first + LAG); last = Math.min(length, last + 1); const holes = [], gaps = [];
  for (let i = first; i < last;) { if (height[i] >= half) { i++; continue; } let to = i; while (to < last && height[to] < half) to++; const size = ms(to - i + LAG); if (size >= 2) { holes.push({ at: round(ms(i - first) / 1000, 2), ms: round(size) }); gaps.push([i, to + LAG]); } i = to; }
  // In blocks of 20 ms, each against one even wave of the pitch that was found: what is left over is noise, and a block whose wave is not where the last one said is a jump.
  const size = 960, fit = (data, i, f) => { const w = 2 * Math.PI * f / RATE; let cc = 0, ss = 0, cs = 0, xc = 0, xs = 0, xx = 0; for (let n = 0; n < size; n++) { const c = Math.cos(w * (i + n - first)), s = Math.sin(w * (i + n - first)), x = data[i + n]; cc += c * c; ss += s * s; cs += c * s; xc += x * c; xs += x * s; xx += x * x; }
    const d = cc * ss - cs * cs, a = (xc * ss - xs * cs) / d, b = (xs * cc - xc * cs) / d; return { height: Math.hypot(a, b), phase: Math.atan2(-b, a), rest: Math.sqrt(Math.max(0, xx - a * xc - b * xs) / size) }; };
  const turn = v => v - 2 * Math.PI * Math.round(v / (2 * Math.PI)), whole = []; for (let i = first; i + size <= last; i += size) whole.push(gaps.some(([a, b]) => a < i + size && b > i) ? null : i);
  const turns = f => { const out = []; let was = null; for (const i of whole) { const now = i === null ? null : { i, ...fit(left, i, f) }; if (was && now) out.push({ i, by: turn(now.phase - was.phase) }); was = now; } return out; };
  let pitch = 440; for (let n = 0; n < 2; n++) { const v = middle(turns(pitch).map(t => t.by)); if (Number.isFinite(v)) pitch += v / (2 * Math.PI) * RATE / size; }
  const blocks = whole.filter(i => i !== null).map(i => fit(left, i, pitch)), jumps = turns(pitch).filter(t => Math.abs(t.by) > 0.2).map(t => ({ at: round(ms(t.i - first) / 1000, 2), ms: round(t.by / (2 * Math.PI) * 1000 / pitch, 2) }));
  const noise = blocks.map(b => b.rest / (b.height / Math.SQRT2)).sort((a, b) => a - b), rights = whole.filter(i => i !== null).filter((_, n) => n % 10 === 0).map(i => fit(right, i, pitch).height);
  Object.assign(heard, { tone: blocks.length > 0, pitch: round(pitch, 2), level: round(level, 4), right: round(middle(rights), 4), lengthMs: round(ms(last - first)), soundMs: round(ms(last - first) - holes.reduce((sum, h) => sum + h.ms, 0)), holes: holes.length, over20: holes.filter(h => h.ms > 20).length, longestHoleMs: holes.reduce((m, h) => Math.max(m, h.ms), 0), holesAt: [...holes].sort((a, b) => b.ms - a.ms).slice(0, 12), long: holes.filter(h => h.ms > 20),
    jumps: jumps.length, jumpsAt: jumps.slice(0, 12), noiseDb: round(20 * Math.log10(middle(noise) || 1e-9)), worstNoiseDb: round(20 * Math.log10(at(noise, 0.99) || 1e-9)) });
  // When the tone came, and how late each packet was beside the quickest of them: a player has to hold that much.
  const inside = packets.filter((p, n) => places[n] + p.pcm.length / 2 > first && places[n] < last); if (from !== null) heard.firstToneMs = Math.round(inside[0].at - from); heard.toneAt = inside[0].at; heard.toneEndAt = inside.at(-1).at; if (anew.length) heard.anew = anew.map(a => ({ at: round(ms(a.place - first) / 1000, 2), ms: a.ms })); if (late_.size) heard.ranAhead = [...late_.values()].map(t => ({ at: round(ms(places[t.n] - first) / 1000, 2), ms: t.ms, back: t.back }));
  // Each against the quickest of the same clock: a stream that began anew counts its time anew.
  const ours = new Set(inside), clocks = [0, ...anew.map(a => a.n), packets.length], sorted = clocks.slice(1).flatMap((to, k) => { const late = packets.slice(clocks[k], to).filter(p => ours.has(p)).map(p => p.at - p.pts / 1000), least = late.reduce((m, v) => Math.min(m, v), Infinity); return late.map(v => v - least); }).sort((a, b) => a - b); let wait = 0; for (let n = 1; n < inside.length; n++) wait = Math.max(wait, inside[n].at - inside[n - 1].at);
  Object.assign(heard, { lateMs: { median: round(at(sorted, 0.5)), p99: round(at(sorted, 0.99)), most: round(sorted.at(-1)) }, longestWaitMs: round(wait) });
  // The samples against the stream's own clock, in millionths: how even the device that Windows plays to runs. Only where nothing paused.
  if (!silent && !anew.length && packets.length > 500) { const span = packets.at(-1).pts - packets[0].pts, sent = packets.slice(0, -1).reduce((sum, p) => sum + p.pcm.length / 2, 0) * 1e6 / RATE; heard.clockPpm = Math.round((sent / span - 1) * 1e6); }
  return heard;
}
// Where a device went while the tone played, at `from` in the clock of `toneAt`: of the holes from then until `most` ms later the longest, and those with less than 0.2 s of sound between, belong to
// that one change. It is silent in pieces: Windows still gives a bit of sound between the end of the old capture and the beginning of the new one (53109006726, "hidden", first: 113 ms, 16 ms of
// tone, 1768 ms). `ms`: from the first of them to the end of the last, which is what has to keep the limit. `rest`: the holes that belong to no change. `all`: where the device comes and goes
// several times, every hole of that time.
export function change(long, toneAt, from, most, all = false) {
  const inside = long.filter(h => toneAt + h.at * 1000 + h.ms > from - 50 && toneAt + h.at * 1000 < from + most).sort((a, b) => a.at - b.at), end = h => h.at * 1000 + h.ms, longest = inside.reduce((m, h, n) => h.ms > inside[m].ms ? n : m, 0); let a = longest, b = longest;
  while (a > 0 && inside[a].at * 1000 - end(inside[a - 1]) < 200) a--; while (b < inside.length - 1 && inside[b + 1].at * 1000 - end(inside[b]) < 200) b++; const its = all ? inside : inside.slice(a, b + 1); return { ms: its.length ? round(end(its.at(-1)) - its[0].at * 1000) : 0, its, rest: long.filter(h => !its.includes(h)) };
}
// The holes in which the machine itself stood still. `stood`: [{ at, ms }] of a clock beside the sound (sound.exe watch), `at` the end of each standstill, in the clock of `toneAt`. A hole is the machine's
// where such a standstill within the 0.2 s before its end explains all of it but 20 ms; it is told and not judged.
export const machines = (long, toneAt, stood) => long.map(h => { const to = toneAt + h.at * 1000 + h.ms, still = Math.max(0, ...stood.filter(s => s.at > to - h.ms - 200 && s.at - s.ms < to).map(s => s.ms)); return { ...h, ...(still ? { still: round(still) } : {}), ...(h.ms - still <= 20 ? { machine: true } : {}) }; });
// Which device the tone went to, for how long, and every hole over 20 ms there. `uses`: what the program wrote down, [{ at, event, name }], in the clock of `toneAt`. After a change of the device the
// first second is left out, and 0.3 s before one: how long the change takes is another question.
export function stretches(uses, { toneAt, long = [] }) {
  const out = []; let from = null, name = null, changed = false;
  for (const u of uses) { if (u.event === 'plays') { from = u.at + (changed ? 1000 : 0); name = u.name; } else if (from !== null) { const last = u.event === 'closed', to = u.at - (last ? 0 : 300); if (to - from >= 500) { const inside = long.filter(h => toneAt + h.at * 1000 >= from && toneAt + h.at * 1000 < to + (last ? 1000 : 0)), its = inside.filter(h => h.machine || h.start || h.end || h.change).map(h => h.ms); out.push({ name, seconds: round((to - from) / 1000), holes: inside.filter(h => !h.machine && !h.start && !h.end && !h.change).map(h => h.ms), ...(its.length ? { told: its } : {}) }); } from = null; changed = true; } }
  return out;
}
// Of one job, at each load: no hole over 20 ms where the speaker played (isOurs). What the machine's own device had (isOwn) is told beside it.
export function compare(rows, isOurs, isOwn) {
  const sum = (load, is) => rows.filter(r => r.load === load && is(r.name ?? '')).reduce((s, r) => ({ seconds: round(s.seconds + r.seconds), over20: s.over20 + r.holes.length, longest: Math.max(s.longest, ...r.holes), pieces: s.pieces + 1 }), { seconds: 0, over20: 0, longest: 0, pieces: 0 }), wrong = [], loads = {};
  for (const load of new Set(rows.map(r => r.load))) {
    const own = sum(load, isOwn), speaker = sum(load, isOurs), text = s => s.seconds ? `${s.over20} in ${s.seconds} s, the longest ${s.longest} ms` : 'was not heard'; loads[load] = { own, speaker };
    if (load !== 'full' && load !== 'changes' && speaker.over20) wrong.push(`${load}: holes over 20 ms, the speaker ${text(speaker)}; the machine's own device ${text(own)}`);
  }
  return { loads, wrong };
}
// What is wrong with it; nothing: []. `playedMs`: how long the program played, by its own count.
export function faults(heard, { playedMs, hole = 20, off = 100, longer = off, level = 0.25 } = {}) {
  if (!heard.tone) return [heard.packets ? `${heard.packets} packets, no tone in them` : 'no sound'];
  const out = []; if (Math.abs(heard.pitch - 440) > 1) out.push(`the pitch is ${heard.pitch} Hz`); if (heard.longestHoleMs > hole) out.push(`a hole of ${heard.longestHoleMs} ms`);
  if (playedMs !== undefined && (heard.lengthMs < playedMs - off || heard.lengthMs > playedMs + longer)) out.push(`${heard.lengthMs} ms of a tone of ${Math.round(playedMs)} ms`);
  if (Math.abs(20 * Math.log10(heard.level / level)) > 1) out.push(`its level is ${heard.level}, not ${level}`); if (Math.abs(20 * Math.log10(heard.right / heard.level * 2)) > 1) out.push(`left ${heard.level}, right ${heard.right}: not two to one`); return out;
}
