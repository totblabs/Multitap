// node part.mjs <results folder> <minutes> [hello]: shows what machine.mjs says, until the job is over (results/code), the minutes are, or Windows speaks for the first time (hello).
import { execFileSync } from 'node:child_process'; import { copyFileSync, existsSync, mkdirSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from 'node:fs'; import { join } from 'node:path';
const [out, minutes, hello] = process.argv.slice(2), log = join(out, 'machine.log'), code = join(out, 'code'), end = Date.now() + Number(minutes) * 60_000; let shown = existsSync(log) && !hello ? statSync(log).size : 0;
const show = () => { if (!existsSync(log)) return; const text = readFileSync(log); if (text.length > shown) { process.stdout.write(text.subarray(shown)); shown = text.length; } };
const alive = () => { try { execFileSync('pgrep', ['-f', 'win11-qa/machine.mjs']); return true; } catch { return false; } };
await new Promise(r => setTimeout(r, 2000));
while (Date.now() < end && !existsSync(code) && !(hello && existsSync(join(out, 'hello')))) { show(); if (!alive()) { await new Promise(r => setTimeout(r, 3000)); if (!existsSync(code)) { console.log('the driver is gone'); if (existsSync('machine.out')) console.log(readFileSync('machine.out', 'utf8').slice(-3000)); writeFileSync(code, '93'); } } await new Promise(r => setTimeout(r, 1000)); }
await new Promise(r => setTimeout(r, 1000)); show();
// A copy for the upload: what the machine still writes, or takes away again, would end it.
const copy = out + '-so-far', take = (from, to) => { mkdirSync(to, { recursive: true }); for (const e of readdirSync(from, { withFileTypes: true })) try { if (e.isDirectory()) take(join(from, e.name), join(to, e.name)); else copyFileSync(join(from, e.name), join(to, e.name)); } catch { } };
rmSync(copy, { recursive: true, force: true }); take(out, copy);
