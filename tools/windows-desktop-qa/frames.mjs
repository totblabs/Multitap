// Looks at the pixels of the pictures the viewer kept (<what>-<width>x<height>.h264): the size, the four colours of screen.ps1 in their places, no
// torn or grey picture, and the white square walking. Needs ffmpeg and ffprobe.
//   node frames.mjs <folder with the .h264 files>
import { spawnSync } from 'node:child_process';
import { readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const folder = process.argv[2], files = readdirSync(folder).map(name => name.match(/-(\d+)x(\d+)\.h264$/)).filter(Boolean).map(m => [m.input, [Number(m[1]), Number(m[2])]]);
if (!files.length) { console.log('FAIL no pictures were kept'); process.exit(1); }
const run = (program, args) => { const r = spawnSync(program, args, { maxBuffer: 2 ** 31 - 1 }); if (r.status !== 0) throw Error(`${program}: ${String(r.stderr).slice(-400)}`); return r; };
const want = { red: [255, 0, 0], lime: [0, 255, 0], blue: [0, 0, 255], yellow: [255, 255, 0] }, off = (a, b) => Math.max(...a.map((v, n) => Math.abs(v - b[n])));
const rows = [], lines = name => readFileSync(join(folder, name), 'utf8').trim().split('\n');
const painted = lines('screen-events.txt').map(v => JSON.parse(v)).filter(v => v.event === 'painted');
for (const [name, [w, h]] of files) {
  const row = { name, ok: false }; rows.push(row);
  try {
    const file = join(folder, name), stream = JSON.parse(run('ffprobe', ['-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height,profile,pix_fmt,color_range,color_space', '-of', 'json', file]).stdout).streams[0];
    row.stream = stream; if (stream.width !== w || stream.height !== h) throw Error(`${stream.width}x${stream.height}, not ${w}x${h}`);
    const { stdout: raw, stderr } = run('ffmpeg', ['-v', 'error', '-i', file, '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-']), size = w * h * 3, count = raw.length / size;
    if (String(stderr).trim()) throw Error('the decoder complained: ' + String(stderr).slice(0, 300));
    if (!Number.isInteger(count) || count < 20) throw Error(`${count} pictures`);
    const at = (n, x, y) => { const o = n * size + (y * w + x) * 3; return [raw[o], raw[o + 1], raw[o + 2]]; }, places = new Set(); let worst = 0, first = null, early = '';
    // The desktop has the new size a moment before the picture on it is drawn anew. A picture that came before that, or
    // within 250 ms after it (the way to the viewer), may show the earlier one; from the first right one on, all others must be right.
    // Windows itself draws its taskbar over the bottom 48 lines for a moment after a new size: those lines may be wrong for a second.
    // The size comes back in every round; the kept pictures are of the last one.
    const came = lines(name + '.at').map(Number), drawn = painted.findLast(v => v.width === w && v.height === h && v.at <= came.at(-1))?.at;
    if (!drawn || came.length !== count) throw Error(`no time to compare: drawn ${drawn}, ${came.length} times for ${count} pictures`);
    for (let n = 0; n < count; n++) {
      let wrong = '', all9 = [], taskbar = true;
      // Nine places in each quarter, away from the line the square walks on.
      for (const [colour, left, top] of [['red', 0, 0], ['lime', 1, 0], ['blue', 0, 1], ['yellow', 1, 1]]) for (const a of [.1, .25, .4]) for (const b of [.05, .2, .38]) {
        const x = Math.round(w * (left ? .5 + a : a)), y = Math.round(h * (top ? 1 - b : b)), d = off(at(n, x, y), want[colour]);
        if (d > 24 && y < h - 48) taskbar = false;
        if (d > 24) all9.push(`${at(n, x, y)} at ${x},${y}`);
        if (d > 24) wrong ||= `picture ${n}: ${at(n, x, y)} at ${x},${y}, not ${colour}`; else if (first !== null) worst = Math.max(worst, d);
      }
      if (wrong) { if (came[n] > drawn + (taskbar ? 1000 : 250) || first !== null && !taskbar) { run('ffmpeg', ['-v', 'error', '-y', '-i', file, '-vf', `select=eq(n\\,${n})`, '-frames:v', '1', join(folder, `wrong-${name}-${n}.png`)]); throw Error(`${wrong}, ${came[n] - drawn} ms after the desktop had drawn it; every wrong place: ${all9.join('; ')}`); } early = wrong; continue; }
      first ??= n; const white = []; for (let x = 0; x < w; x++) if (at(n, x, h >> 1).every(v => v > 225)) white.push(x);
      if (white.length > 8) places.add(white[0]);
    }
    if (first === null) throw Error(early); Object.assign(row, { pictures: count, firstRight: first, firstRightMs: came[first] - drawn, worstColourError: worst, squarePlaces: places.size });
    if (places.size < (count - first) / 4) throw Error(`the square was at ${places.size} places in ${count} pictures`);
    row.ok = true;
  } catch (error) { row.error = String(error.message ?? error); }
  console.log(row.ok ? 'PASS' : 'FAIL', JSON.stringify(row));
}
writeFileSync(join(folder, 'frames.json'), JSON.stringify(rows, null, 1));
process.exit(rows.every(r => r.ok) ? 0 : 1);
