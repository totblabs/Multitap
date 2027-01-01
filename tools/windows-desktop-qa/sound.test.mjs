// node --test sound.test.mjs: the measuring itself, with sound made here. Each fault that a stream can have must be found, and a good one must have none.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { test } from 'node:test';
import { change, compare, decode, faults, machines, measure, ogg, packet, stretches } from './sound.mjs';

// `seconds` of 440 Hz as the Host sends it: 10 ms a packet, the left side twice as loud. `edit` may change the samples or the times.
function tone(seconds, { pitch = 440, level = 0.25, start = 3_000_000, silence = 0, sample = (n, v) => v, pts = (n, t) => t, drop = () => false, arrive = (n, t) => t } = {}) {
  const out = []; let phase = 0, clock = 0;
  for (let n = 0; n < (seconds + silence) * 100; n++) {
    const message = Buffer.alloc(12 + 1920); message[0] = 2; message.writeBigUInt64LE(BigInt(Math.round(pts(n, start + n * 10_000))), 4);
    for (let i = 0; i < 480; i++, clock++) { const quiet = clock < silence * 48_000, v = quiet ? 0 : sample(clock - silence * 48_000, Math.sin(phase) * level); if (!quiet) phase += 2 * Math.PI * pitch / 48_000; message.writeInt16LE(Math.round(v * 32767), 12 + i * 4); message.writeInt16LE(Math.round(v / 2 * 32767), 14 + i * 4); }
    if (!drop(n)) out.push(packet(arrive(n, 1000 + n * 10), message));
  }
  return out;
}
const near = (value, want, by, what) => assert.ok(Math.abs(value - want) <= by, `${what}: ${value}, not ${want}`);
test('a whole tone has no fault', () => {
  const v = measure(decode(tone(5, { silence: 0.5 }), false), { from: 900 }); assert.deepEqual(faults(v, { playedMs: 5000 }), []);
  near(v.pitch, 440, 0.01, 'pitch'); near(v.level, 0.25, 0.002, 'level'); near(v.right, 0.125, 0.002, 'right'); near(v.lengthMs, 5000, 2, 'length'); assert.equal(v.holes, 0); assert.equal(v.jumps, 0); assert.equal(v.firstPacketMs, 100); assert.equal(v.firstToneMs, 600); assert.ok(v.noiseDb < -60); near(v.clockPpm, 0, 5, 'clock');
});
test('silence, nothing, and something else', () => {
  assert.deepEqual(faults(measure([])), ['no sound']); assert.match(faults(measure(decode(tone(2, { level: 0 }), false)))[0], /no tone in them/);
  assert.match(faults(measure(decode(tone(3, { pitch: 447 }), false)))[0], /pitch is 447/); assert.match(faults(measure(decode(tone(3, { level: 0.1 }), false)))[0], /level is 0\.1/);
});
test('a hole that was sent as silence', () => {
  for (const size of [3, 15, 25, 300]) { const v = measure(decode(tone(5, { sample: (n, s) => n >= 96_000 && n < 96_000 + size * 48 ? 0 : s }), false)); assert.equal(v.holes, 1, size); near(v.longestHoleMs, size, 1, 'hole'); near(v.holesAt[0].at, 2, 0.02, 'place'); assert.equal(faults(v, { playedMs: 5000 }).length, size > 20 ? 1 : 0); }
});
test('a hole that was not sent at all', () => {
  const lost = measure(decode(tone(5, { drop: n => n >= 200 && n < 205 }), false)); assert.equal(lost.holes, 1); near(lost.longestHoleMs, 50, 1, 'hole'); assert.equal(lost.pauses, 1); near(lost.lengthMs, 5000, 2, 'length');
  // The device came back after a second: the tone goes on where it was, its times do not.
  const away = measure(decode(tone(5, { pts: (n, t) => n >= 200 ? t + 1_000_000 : t }), false)); near(away.longestHoleMs, 1000, 1, 'hole'); near(away.lengthMs, 6000, 2, 'length'); near(away.soundMs, 5000, 2, 'sound');
});
// As recorded in 53114290136: at another size the stream begins anew, its time counts from 0.17 s again, and the samples of half a second never come. Nothing but the time of arrival says so.
test('a stream that begins anew says how long the sound was away', () => {
  const again = (n, t) => n >= 200 ? 173_519 + (n - 200) * 10_000 : t, v = measure(decode(tone(5, { pts: again, drop: n => n >= 200 && n < 250 }), false));
  assert.equal(v.over20, 1); near(v.longestHoleMs, 500, 2, 'hole'); near(v.holesAt[0].at, 2, 0.02, 'place'); near(v.lengthMs, 5000, 3, 'length'); assert.deepEqual(v.anew, [{ at: 2, ms: 500 }]); assert.equal(v.backwards, 1); near(v.lateMs.most, 0, 1, 'late'); assert.equal(v.clockPpm, undefined);
  // Packets that come a little early or late beside it change nothing, and a new clock without a loss is no hole.
  const shaken = measure(decode(tone(5, { pts: again, drop: n => n >= 200 && n < 250, arrive: (n, t) => t + n * 7919 % 9 }), false)); near(shaken.longestHoleMs, 500, 6, 'hole');
  const whole = measure(decode(tone(5, { pts: again }), false)); assert.equal(whole.over20, 0); near(whole.lengthMs, 5000, 2, 'length'); assert.deepEqual(whole.anew, [{ at: 2, ms: 0 }]);
});
// As recorded in 53109006726, speaker-vm and its own card: at 2 s the stream's time runs ahead by the first number and comes back by the second some packets later. All samples are there.
test('time that runs ahead and comes back is no hole', () => {
  for (const [ahead, back, later] of [[26.7, 21.1, 3], [20.3, 19.5, 1], [21.5, 16.6, 1], [10.3, 20.8, 3]]) { const moved = (n, t) => t + (n >= 200 ? ahead * 1000 : 0) - (n >= 200 + later ? back * 1000 : 0), v = measure(decode(tone(5, { pts: moved }), false));
    assert.equal(v.holes, 0, ahead); assert.deepEqual(v.ranAhead, [{ at: 2, ms: ahead, back }]); near(v.lengthMs, 5000, 2, 'length'); assert.deepEqual(faults(v, { playedMs: 5000 }), []); }
});
test('time that runs ahead over lost sound stays a hole', () => {
  const ahead = (n, t) => t + (n >= 200 ? 26_700 : 0) - (n >= 203 ? 21_100 : 0);
  // 26.7 ms really left out of the wave, and the time comes back all the same: the wave decides.
  let phase = 0; const cut = measure(decode(tone(5, { pts: ahead, sample: n => { if (n === 96_000) phase += 26.7 * 48 * 2 * Math.PI * 440 / 48_000; phase += 2 * Math.PI * 440 / 48_000; return Math.sin(phase) * 0.25; } }), false)); assert.equal(cut.over20, 1); near(cut.longestHoleMs, 26.7, 1, 'hole'); assert.equal(cut.ranAhead, undefined);
  // Three packets that never came: nothing comes back.
  const lost = measure(decode(tone(5, { drop: n => n >= 200 && n < 203 }), false)); assert.equal(lost.over20, 1); near(lost.longestHoleMs, 30, 1, 'hole'); assert.equal(lost.ranAhead, undefined);
  // Back only after 0.2 s, or only a little of it: as before.
  for (const [back, later] of [[21_100, 20], [5_000, 3]]) { const v = measure(decode(tone(5, { pts: (n, t) => t + (n >= 200 ? 26_700 : 0) - (n >= 200 + later ? back : 0) }), false)); assert.equal(v.over20, 1, back); assert.equal(v.ranAhead, undefined); }
  // Without a tone across it there is nothing to judge by: as before.
  const quiet = measure(decode(tone(5, { pts: ahead, sample: (n, v) => n >= 95_000 && n < 97_000 ? 0 : v }), false)); near(quiet.longestHoleMs, 41.7 + 26.7, 2, 'hole'); assert.equal(quiet.ranAhead, undefined);
});
test('samples left out or played twice are jumps, times that wander are none', () => {
  let phase = 0; const cut = measure(decode(tone(4, { sample: n => { if (n === 100_000) phase += 20 * 2 * Math.PI * 440 / 48_000; phase += 2 * Math.PI * 440 / 48_000; return Math.sin(phase) * 0.25; } }), false)); assert.ok(cut.jumps >= 1); near(cut.jumpsAt.reduce((sum, j) => sum + j.ms, 0), 20 / 48, 0.05, 'jump');
  const wander = measure(decode(tone(20, { pts: (n, t) => t * 1.0005 }), false)); assert.equal(wander.holes, 0); assert.equal(wander.jumps, 0); assert.equal(wander.pauses, 0); near(wander.clockPpm, -500, 10, 'clock');
});
test('packets that come late', () => { const v = measure(decode(tone(5, { arrive: (n, t) => n >= 300 && n < 308 ? 1000 + 308 * 10 : t }), false)); near(v.lateMs.most, 80, 1, 'late'); near(v.longestWaitMs, 90, 1, 'wait'); assert.equal(v.holes, 0); });
test('noise is told', () => { const v = measure(decode(tone(3, { sample: (n, s) => s + (n % 7 < 3 ? 0.02 : -0.015) }), false)); assert.ok(v.noiseDb > -25 && v.noiseDb < -10, v.noiseDb); });
test('a machine that stood still itself', () => {
  const long = [{ at: 2, ms: 45 }, { at: 4, ms: 45 }, { at: 6, ms: 45 }, { at: 8, ms: 300 }], v = machines(long, 1000, [{ at: 3020, ms: 30 }, { at: 5030, ms: 12 }, { at: 9200, ms: 250 }]);
  assert.deepEqual(v, [{ at: 2, ms: 45, still: 30, machine: true }, { at: 4, ms: 45, still: 12 }, { at: 6, ms: 45 }, { at: 8, ms: 300, still: 250 }]); // all but 15 ms; too short; none there; 50 ms of it are not explained
  assert.deepEqual(stretches([{ at: 1000, event: 'plays', name: 's' }, { at: 11_000, event: 'closed', name: 's' }], { toneAt: 1000, long: v }), [{ name: 's', seconds: 10, holes: [45, 45, 300], told: [45] }]);
});
// The tone went to the card for 5 s and then to the speaker: a hole of each belongs to the device that played, the change itself to neither.
test('each hole belongs to the device that played', () => {
  const uses = [{ at: 1000, event: 'plays', name: 'Card' }, { at: 6000, event: 'moved', name: 'Card' }, { at: 7000, event: 'plays', name: 'Speaker' }, { at: 17_000, event: 'closed', name: 'Speaker' }];
  const v = stretches(uses, { toneAt: 1000, long: [{ at: 2, ms: 30 }, { at: 5, ms: 1000 }, { at: 6.5, ms: 80 }, { at: 9, ms: 25 }, { at: 15.99, ms: 33 }] });
  assert.deepEqual(v, [{ name: 'Card', seconds: 4.7, holes: [30] }, { name: 'Speaker', seconds: 9, holes: [25, 33] }]); assert.deepEqual(stretches([], { toneAt: 0 }), []);
  assert.deepEqual(stretches([{ at: 0, event: 'plays', name: 'Card' }, { at: 300, event: 'lost', name: 'Card' }], { toneAt: 0, long: [] }), []); // too short to say anything
});
test('the silence as a device goes', () => {
  // 53109006726, "hidden", first: the output went 2283 ms after Connect, the tone is heard from 619 ms on.
  const long = [{ at: 0.4, ms: 31.3 }, { at: 1.77, ms: 113.4 }, { at: 1.88, ms: 1767.5 }]; let v = change(long, 619, 2283, 4200); assert.deepEqual([v.ms, v.its.length, v.rest], [1877.5, 2, [long[0]]]);
  // A hole later than that is no part of it, within the limit or not; neither is one before.
  v = change([...long, { at: 5, ms: 200 }, { at: 9, ms: 40 }], 619, 2283, 4200); assert.deepEqual([v.ms, v.rest.map(h => h.at)], [1877.5, [0.4, 5, 9]]); assert.deepEqual(change([...long, { at: 5, ms: 200 }], 619, 2283, 4200, true).rest, [long[0]]);
  v = change([{ at: 1.76, ms: 31.3 }], 568, 2238, 1000); assert.deepEqual([v.ms, v.rest.length], [31.3, 0]); assert.deepEqual(change([], 0, 0, 1000), { ms: 0, its: [], rest: [] });
  assert.ok(change([{ at: 1.7, ms: 300 }, { at: 2.1, ms: 800 }], 568, 2238, 1000).ms > 1000); // in pieces or not, the whole has to keep the limit
});
test('the speaker beside the machine\'s own device', () => {
  const row = (name, load, seconds, ...holes) => ({ name, load, seconds, holes }), judge = (...rows) => compare(rows, n => n === 's', n => n === 'c').wrong;
  // Around a change of size or a line that breaks the holes are told by the step itself; the end of a tone is no hole either.
  assert.deepEqual(judge(row('s', 'changes', 16, 31.3, 30.8)), []); assert.equal(judge(row('s', 'rest', 16, 31.3)).length, 1);
  assert.deepEqual(stretches([{ at: 0, event: 'plays', name: 's' }, { at: 9860, event: 'closed', name: 's' }], { toneAt: 0, long: [{ at: 9.84, ms: 22, end: true }, { at: 5, ms: 22 }] }), [{ name: 's', seconds: 9.9, holes: [22], told: [22] }]);
  assert.deepEqual(judge(row('c', 'rest', 20), row('s', 'rest', 20)), []); assert.deepEqual(judge(row('s', 'rest', 20)), []);
  assert.equal(judge(row('c', 'rest', 20, 30, 40), row('s', 'rest', 20, 21)).length, 1); // the own device's holes excuse none
  assert.equal(judge(row('s', 'rest', 20, 21), row('s', 'rest', 30), row('s', 'game', 60, 30)).length, 2); // each load by itself
  assert.deepEqual(judge(row('c', 'rest', 20, 30), row('headset', 'rest', 9, 2058), row('s', 'full', 20, 300)), []); // neither is the speaker; every processor full is told only
});
// What the Host sends is Opus where the viewer asks for it. Needs ffmpeg with an Opus encoder.
const ffmpeg = process.env.FFMPEG || 'ffmpeg', has = spawnSync(ffmpeg, ['-version'], { windowsHide: true }).status === 0;
test('Opus', { skip: has ? false : 'no ffmpeg here' }, () => {
  const pcm = Buffer.concat(tone(5).map(p => p.body)), made = spawnSync(ffmpeg, ['-v', 'error', '-f', 's16le', '-ar', '48000', '-ac', '2', '-i', 'pipe:0', '-c:a', 'libopus', '-application', 'lowdelay', '-frame_duration', '10', '-b:a', '128k', '-f', 'ogg', '-page_duration', '1', 'pipe:1'], { input: pcm, maxBuffer: 1 << 26, windowsHide: true }); assert.equal(made.status, 0, String(made.stderr));
  const bodies = []; for (let i = 0, b = made.stdout; i < b.length;) { const n = b[i + 26]; let o = i + 27 + n, size = 0; for (let k = 0; k < n; k++) { size += b[i + 27 + k]; if (b[i + 27 + k] < 255) { bodies.push(b.subarray(o, o + size)); o += size; size = 0; } } i = o; }
  const packets = bodies.slice(2).map((body, n) => ({ at: n * 10, pts: n * 10_000, body: Buffer.concat([Buffer.from([n & 255, n >> 8]), body]) })); assert.ok(ogg(packets).length > 1000);
  const v = measure(decode(packets, true)); near(v.pitch, 440, 0.05, 'pitch'); near(v.level, 0.25, 0.01, 'level'); near(v.lengthMs, 5000, 15, 'length'); assert.equal(v.holes, 0); assert.ok(v.noiseDb < -25, v.noiseDb); assert.equal(decode(packets.filter((_, n) => n !== 50), true).missing, 1);
});
