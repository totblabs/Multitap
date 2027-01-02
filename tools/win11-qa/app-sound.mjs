// What the Windows app played over the changes of its window's size (job-app-sound.ps1), read by heard() of tools/android-device-qa/desktop-sound.mjs.
//   node app-sound.mjs <samples> <what "sound.exe record" said> <the stand-in Host's state> <this clock less the Host's, ms> <changes before this part> <file for the whole result> [sizes|holes]
import { readFileSync, writeFileSync } from 'node:fs';
import { heard } from '../android-device-qa/desktop-sound.mjs';
const [raw, told, state, less, before, out, what = 'sizes'] = process.argv.slice(2), json = file => JSON.parse(readFileSync(file, 'utf8').replace(/^\uFEFF/, ''));
const bytes = readFileSync(raw), record = json(told), sizes = json(state)[what].slice(Number(before));
if (record.error || record.rate !== 48000) throw Error(`the recorder said ${JSON.stringify(record)}`);
const sound = new Int16Array(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + (bytes.length & ~1)));
const result = heard(sound, record.from, sizes.map(s => s.at + Number(less)));
Object.assign(result, { infoMs: sizes.map(s => s.infoMs), holes: record.holes.length, holesMs: Math.round(record.holes.reduce((a, h) => a + h.ms, 0)) });
writeFileSync(out, JSON.stringify(result));
const { rows, infoMs, ...short } = result; console.log(JSON.stringify(short), 'longest', rows.map(r => r.longestMs).join(' '), 'weak', rows.map(r => r.weakMs).join(' '));
