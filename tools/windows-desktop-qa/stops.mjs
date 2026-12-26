// The Host's service stopped and started again and again, as an update and a removal do it: after a stream, under one, and
// without any. Every process of it must end by itself. One that dies there does so behind the last word of the service
// ("stopped"), so nothing else shows it: Windows' own record and a dump do. With `heap` Windows checks every piece of memory
// of the Host's program (full page heap): what is used after it was given back is caught where it happens, not later.
// With minutes, each process is used that long in all the ways of soak.mjs before it is stopped: one that has lived a while holds more.
//   node stops.mjs <origin> <control> <out folder> <rounds> [heap | plain] [minutes] [seed]
import { execFileSync, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { connect, now, oneDisplay, out, signIn, signOut, sleep, state, until } from './viewer.mjs';

const rounds = Number(process.argv[5]), heap = process.argv[6] === 'heap', minutes = Number(process.argv[7] ?? 0), seed = Number(process.argv[8] ?? 1); if (!(rounds > 0)) throw Error('how many rounds?');
const service = 'MultitapHost', program = 'MultitapHost.exe', folder = join(out, 'dumps'); mkdirSync(folder, { recursive: true });
const run = (file, ...args) => execFileSync(file, args, { encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'] });
const options = `HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\${program}`, dumps = `HKLM\\SOFTWARE\\Microsoft\\Windows\\Windows Error Reporting\\LocalDumps\\${program}`;
// The stacks of every thread, and the memory they point at.
run('reg.exe', 'add', dumps, '/v', 'DumpFolder', '/t', 'REG_EXPAND_SZ', '/d', folder, '/f'); run('reg.exe', 'add', dumps, '/v', 'DumpCount', '/t', 'REG_DWORD', '/d', '20', '/f');
run('reg.exe', 'add', dumps, '/v', 'DumpType', '/t', 'REG_DWORD', '/d', '0', '/f'); run('reg.exe', 'add', dumps, '/v', 'CustomDumpFlags', '/t', 'REG_DWORD', '/d', String(0x1 | 0x20 | 0x40 | 0x1000), '/f');
if (heap) { run('reg.exe', 'add', options, '/v', 'GlobalFlag', '/t', 'REG_SZ', '/d', '0x02000000', '/f'); run('reg.exe', 'add', options, '/v', 'PageHeapFlags', '/t', 'REG_SZ', '/d', '0x3', '/f'); }

const query = () => { const text = run('sc.exe', 'queryex', service); return { state: Number(/STATE\s*:\s*(\d+)/.exec(text)[1]), pid: Number(/PID\s*:\s*(\d+)/.exec(text)[1]) }; };
const lives = pid => { try { process.kill(pid, 0); return true; } catch (error) { return error.code === 'EPERM'; } };
const files = () => readdirSync(folder).filter(name => name.endsWith('.dmp'));
const slow = heap ? 3 : 1, rows = [];
async function stop() {
  const { pid } = query(), began = now(); if (!pid) throw Error('the service has no process'); run('sc.exe', 'stop', service);
  const stopped = await until('the service to say "stopped"', 60_000 * slow, () => query().state === 1), gone = await until('its process to be gone', 60_000, () => !lives(pid), 10);
  return { pid, stoppedMs: stopped.ms, goneMs: Math.round(now() - began), afterStoppedMs: gone.ms };
}
async function start() {
  const began = now(); run('sc.exe', 'start', service); await until('the service to run', 60_000 * slow, () => query().state === 4);
  await until('the Host at the server', 90_000 * slow, async () => { const { host } = await state(); return host?.connected && host.capabilities?.streaming; }, 100); return Math.round(now() - began);
}
const kinds = minutes > 0 ? ['used'] : ['stream', 'under', 'none']; await signIn();
// The one that runs now started without the checks.
const first = await stop(); console.log(`stops: ${rounds} rounds${heap ? ', memory checked' : ''}; the process that was there: ${JSON.stringify(first)}`); await start();
for (let n = 0; n < rounds; n++) {
  const kind = kinds[n % kinds.length], row = { at: new Date().toISOString(), n, kind, ok: true }, before = files().length; let stream;
  try {
    if (kind === 'used') {
      // Its own faults are another test's: only how the process ends counts here.
      const used = spawnSync(process.execPath, [fileURLToPath(new URL('soak.mjs', import.meta.url)), ...process.argv.slice(2, 5), String(minutes), String(seed * 1000 + n)], { stdio: 'ignore', timeout: (minutes + 4) * 60_000 });
      row.soak = used.status; await sleep((n % 4) * 700);
    } else if (kind !== 'none') {
      await until('one virtual monitor', 60_000 * slow, () => oneDisplay().then(() => true, () => false), 500); stream = await connect(1600, 900); await stream.pictures(30, 30_000 * slow); row.firstPictureMs = stream.firstPictureMs;
      if (kind === 'stream') { await stream.stop(); await until('the session to be gone', 20_000 * slow, async () => (await state()).sessions.length === 0); await sleep((n % 4) * 700); }
    } else await sleep((n % 5) * 900);
    Object.assign(row, await stop());
  } catch (error) { row.ok = false; row.error = String(error.message ?? error).slice(0, 400); }
  // Windows writes the dump while the process is held: it is there when the process is gone.
  const died = files().length - before; if (died) { row.ok = false; row.dumps = died; }
  rows.push(row); console.log(JSON.stringify(row));
  if (query().state !== 4) row.startMs = await start(); if (stream && !stream.closed) { try { stream.ws.terminate(); } catch { } }
}
await signOut().catch(() => {});
if (heap) run('reg.exe', 'delete', options, '/f'); run('reg.exe', 'delete', dumps, '/f');
const cdb = 'C:\\Program Files (x86)\\Windows Kits\\10\\Debuggers\\x64\\cdb.exe';
for (const name of files().slice(0, 8)) if (existsSync(cdb)) try {
  writeFileSync(join(out, name.replace(/dmp$/, 'txt')), execFileSync(cdb, ['-z', join(folder, name), '-y', 'srv*C:\\sym*https://msdl.microsoft.com/download/symbols', '-c', '.lastevent;.ecxr;r;kn 60;~*kn 50;lm;q'], { encoding: 'utf8', timeout: 240_000, maxBuffer: 64 << 20 }));
} catch (error) { console.log(`${name}: not read, ${String(error.message ?? error).slice(0, 200)}`); }
const after = rows.map(r => r.afterStoppedMs).filter(v => v !== undefined).sort((a, b) => a - b), whole = rows.map(r => r.goneMs).filter(v => v !== undefined).sort((a, b) => a - b), middle = v => v[v.length >> 1];
const result = { rounds, heap, bad: rows.filter(r => !r.ok).length, dumps: files().map(name => ({ name, bytes: statSync(join(folder, name)).size })), afterStoppedMs: { median: middle(after), max: after.at(-1) }, goneMs: { median: middle(whole), max: whole.at(-1) }, rows };
writeFileSync(join(out, 'stops.json'), JSON.stringify(result, null, 1)); console.log(JSON.stringify({ ...result, rows: undefined })); process.exit(result.bad ? 1 : 0);
