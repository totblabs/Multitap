// node machine.mjs <job> <results folder>: installs Windows 11 from windows.iso in a virtual machine without anybody, lets it fetch and run
// job-<job>.ps1 (start.ps1), and keeps what it sends. A picture of its screen every few seconds, as nobody can look at it.
// A job that needs more than 65 minutes says so in its first line: # minutes: 200
// "# no pictures" among the first lines: none from the moment Windows is at its desktop, but where the job asks for one ('!picture'). Each picture stops the sound card of the virtual machine for 20 to 40 ms and its
// USB headset for 2 s: every hole in the sound of the machine's own devices came from it (runs 53095272925 and 53099149769).
import { execFileSync, spawn } from 'node:child_process'; import { createReadStream, createWriteStream, existsSync, mkdirSync, readFileSync, readdirSync, statSync, writeFileSync, appendFileSync, copyFileSync, unlinkSync } from 'node:fs';
import { randomUUID } from 'node:crypto'; import { createServer } from 'node:http'; import { connect } from 'node:net'; import { join, normalize } from 'node:path';
const [job, out] = process.argv.slice(2), here = import.meta.dirname, began = Date.now(), at = () => ((Date.now() - began) / 1000).toFixed(0).padStart(5);
if (!/^[a-z0-9-]+$/.test(job) || !existsSync(join(here, `job-${job}.ps1`))) throw Error('no such job'); mkdirSync(join(out, 'screens'), { recursive: true }); mkdirSync('serve', { recursive: true });
const say = (...a) => { const t = at() + ' ' + new Date().toISOString().slice(11, 19) + ' ' + a.join(' '); console.log(t); appendFileSync(join(out, 'machine.log'), t + '\n'); };
const text = readFileSync(join(here, `job-${job}.ps1`), 'utf8'), limit = Number(/^# minutes: (\d+)/.exec(text)?.[1] ?? 65) * 60_000;
copyFileSync(join(here, 'start.ps1'), 'serve/start.ps1'); copyFileSync(join(here, `job-${job}.ps1`), 'serve/job.ps1');
let code = null, wake = null; const wanted = [];
createServer((q, r) => {
  const name = normalize(decodeURIComponent(q.url.split('?')[0])).replace(/^[/\\]+/, ''); if (name.includes('..')) { r.writeHead(400).end(); return; }
  if (q.method === 'POST' || q.method === 'PUT') {
    const body = then => { let t = ''; q.on('data', d => t += d).on('end', () => { then(t.trim()); r.end(); }); };
    if (name === 'say') return body(t => { say('|', t.slice(0, 6000)); if (!existsSync(join(out, 'hello'))) writeFileSync(join(out, 'hello'), t); });
    if (name === 'press') return body(t => wanted.push(...t.split(/\s+/)));
    if (name === 'done') return body(t => { say('done', t); code = Number(t); if (!Number.isInteger(code)) code = 92; });
    const file = join(out, name.replace(/[^A-Za-z0-9._-]/g, '_')); q.pipe(createWriteStream(file)).on('finish', () => { say('got', file, statSync(file).size); r.end(); }); return;
  }
  const file = join('serve', name); if (!existsSync(file) || !statSync(file).isFile()) { r.writeHead(404).end(); return; } r.writeHead(200, { 'Content-Type': /\.(ps1|txt)$/.test(name) ? 'text/plain' : 'application/octet-stream', 'Content-Length': statSync(file).size }); createReadStream(file).pipe(r);
}).listen(8000);
// "# modern standby" among the job's first lines: a machine that has it, as mini PCs and notebooks do, from before the account is made. This virtual one has not; the switch is Windows' own, for measuring here only.
const answer = readFileSync(join(here, 'autounattend.xml'), 'utf8'), standby = text.split('\n').slice(0, 6).some(l => l.startsWith('# modern standby')); mkdirSync('answer', { recursive: true }); writeFileSync('answer/autounattend.xml', standby ? answer.replace('<!--modern standby', '').replace('modern standby-->', '') : answer);
execFileSync('genisoimage', ['-quiet', '-J', '-r', '-V', 'ANSWER', '-o', 'answer.iso', 'answer/autounattend.xml']); execFileSync('qemu-img', ['create', '-q', '-f', 'qcow2', 'disk.qcow2', '64G']); copyFileSync('/usr/share/OVMF/OVMF_VARS_4M.fd', 'vars.fd');
const memory = Math.min(12, Math.floor(Number(/MemTotal:\s+(\d+)/.exec(readFileSync('/proc/meminfo', 'utf8'))[1]) / 1048576) - 3), cores = execFileSync('nproc').toString().trim();
const vm = spawn('qemu-system-x86_64', ['-uuid', randomUUID(), '-machine', 'q35,accel=kvm,smm=off', '-cpu', 'host,hv_relaxed,hv_vapic,hv_spinlocks=0x1fff,hv_time,hv_vpindex,hv_synic,hv_stimer', '-smp', cores + ',sockets=1', '-m', memory + 'G', '-global', 'ICH9-LPC.disable_s3=0',
  '-drive', 'if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd', '-drive', 'if=pflash,format=raw,file=vars.fd',
  '-drive', 'file=disk.qcow2,if=none,id=d,cache=unsafe,discard=unmap', '-device', 'nvme,drive=d,serial=one,bootindex=1',
  '-drive', 'file=windows.iso,if=none,id=c,media=cdrom,readonly=on', '-device', 'ide-cd,drive=c,bus=ide.0,bootindex=2', '-drive', 'file=answer.iso,if=none,id=a,media=cdrom,readonly=on', '-device', 'ide-cd,drive=a,bus=ide.1',
  '-nic', 'user,model=e1000e', '-vga', 'std', '-device', 'intel-hda', '-device', 'hda-duplex,audiodev=s', '-audiodev', 'none,id=s', '-device', 'qemu-xhci,id=x', '-audiodev', 'none,id=u', '-display', 'none', '-rtc', 'base=utc', '-qmp', 'unix:qmp.sock,server=on,wait=off'], { stdio: ['ignore', 'inherit', 'inherit'] });
vm.on('exit', c => { say('the machine ended', c); if (code === null) code = 90; });
writeFileSync('serve/host.txt', readdirSync('serve').find(f => /^Multitap-Host-.*\.exe$/.test(f)) ?? ''); writeFileSync('serve/client.txt', readdirSync('serve').find(f => /^Multitap-\d.*\.exe$/.test(f)) ?? '');
const sleep = ms => new Promise(r => setTimeout(r, ms)); await sleep(1500);
const line = connect('qmp.sock'); line.on('error', e => say('qmp', e.message)); line.setEncoding('utf8'); let rest = '';
line.on('data', t => { const lines = (rest + t).split('\n'); rest = lines.pop(); for (const l of lines) { let m; try { m = JSON.parse(l); } catch { continue; } if (m.error) say('qmp', l.slice(0, 200)); if (m.event && !/RTC_CHANGE|NIC_RX|BLOCK/.test(m.event)) say('event', m.event, JSON.stringify(m.data ?? {}));
  if (m.event === 'SUSPEND' && wake !== null) { const s = wake; wake = null; setTimeout(() => { say('waking it'); ask('system_wakeup'); }, s * 1000); } } });
const ask = (execute, args) => line.write(JSON.stringify({ execute, arguments: args }) + '\n'), key = k => ask('send-key', { keys: k.split('+').map(data => ({ type: 'qcode', data })) }); line.write('{"execute":"qmp_capabilities"}\n');
// "Press any key to boot from CD", once: the disk goes first from then on.
for (let i = 0; i < 14; i++) { key('ret'); await sleep(1000); } say('installing with', memory, 'GB and', cores, 'cores');
let n = 0, next = 0, last = null, picture = false; const quiet = text.split('\n').slice(0, 6).some(l => l.startsWith('# no pictures'));
while (code === null && Date.now() - began < limit) {
  await sleep(200);
  // Windows' own setup can stand still for good (run 53085966840: "Please keep your PC on" for 75 minutes); it is at its desktop after 9 to 15.
  if (!existsSync(join(out, 'hello')) && Date.now() - began > 30 * 60_000) { say('Windows has not come to its desktop in 30 minutes: this machine has shown nothing'); code = 93; break; }
  if (wanted.length) { const k = wanted.shift(); say('key', k); const w = /^!wake@(\d+)$/.exec(k); const later = /^([a-z0-9+_]+)@(\d+)$/.exec(k); if (w) wake = Number(w[1]); else if (later) setTimeout(() => { say('key', later[1]); key(later[1]); }, later[2] * 1000); else if (k === '!wake') ask('system_wakeup'); else if (k === '!power') ask('system_powerdown'); else if (k === '!reset') ask('system_reset'); else if (k === '!plug') ask('device_add', { driver: 'usb-audio', id: 'headset', audiodev: 'u', bus: 'x.0' }); else if (k === '!unplug') ask('device_del', { id: 'headset' }); else if (k === '!picture') picture = true; else key(k); await sleep(120); }
  if (!picture && (Date.now() < next || (quiet && existsSync(join(out, 'hello'))))) continue; next = Date.now() + 8000; picture = false;
  // One that shows what the last showed is not kept.
  if (last && existsSync(last.toString())) { const bytes = readFileSync(last.toString()); if (last.same && bytes.equals(last.same)) unlinkSync(last.toString()); else last.same = bytes; }
  const name = new String(join(process.cwd(), out, 'screens', String(++n).padStart(4, '0') + '-' + at().trim() + '.png')); name.same = last?.same; last = name; ask('screendump', { filename: name.toString(), format: 'png' });
}
if (code === null) { say('not over in time'); code = 91; } writeFileSync(join(out, 'code'), String(code)); vm.kill(); await sleep(500); process.exit(code);
