// Real Proxmox VE servers in virtual machines of a throw-away Linux (.github/workflows/pve.yml), installed by Proxmox's own
// automatic installer from its own ISO. Nothing of them is kept or published.
//
//   a  10.77.0.11  hostname pve      b  10.77.0.12  hostname pve      c  10.77.0.13  hostname pve-c
//
// Each also answers at 10.77.0.<n+40>, an address its certificate does not name: there the setup script pins the certificate itself.
// This machine is 10.77.0.1 on the bridge they share.
import { execFile, execFileSync, spawn } from 'node:child_process'; import { promisify } from 'node:util'; import { randomBytes } from 'node:crypto'; import { connect } from 'node:net';
import { appendFileSync, chmodSync, existsSync, mkdirSync, openSync, readFileSync, writeFileSync } from 'node:fs'; import { join } from 'node:path';
import { renderProxmoxSetup } from '../../server/src/setup-script.mjs';
export const sleep = ms => new Promise(r => setTimeout(r, ms));
export const out = process.env.PVE_QA_RESULTS || 'results', work = process.env.PVE_QA_WORK || 'work', gateway = '10.77.0.1';
mkdirSync(out, { recursive: true }); mkdirSync(work, { recursive: true });
const began = Date.now(), hidden = new Set(); let logName = 'rig'; // PVE_QA_QUIET: only the log file is told what is done (a job about a server that is not released)
// A secret never gets into a log, though its machine is gone when somebody can read it.
export const hide = value => { hidden.add(value); return value; };
export const logTo = name => { logName = name; };
export const say = (...a) => { const t = `${((Date.now() - began) / 1000).toFixed(1).padStart(7)} ${new Date().toISOString().slice(11, 23)} ${a.map(v => typeof v === 'string' ? v : JSON.stringify(v)).join(' ')}`.replace(/[\s\S]+/, t => { for (const h of hidden) t = t.replaceAll(h, '(secret)'); return t; }); console.log(process.env.PVE_QA_QUIET ? '.' : t); appendFileSync(join(out, logName + '.log'), t + '\n'); };
export async function until(what, ask, { limit = 120_000, every = 500 } = {}) {
  const end = Date.now() + limit; let last;
  for (;;) { try { const value = await ask(); if (value) return value; last = value; } catch (error) { last = error.message?.slice(0, 300); } if (Date.now() > end) throw Error(`${what}: not within ${limit / 1000} s (${JSON.stringify(last)})`); await sleep(every); }
}
// What every step of a run shares: the key and the password are made anew for each run and live as long as its machine.
function secrets() {
  const file = join(work, 'password'), key = join(work, 'key');
  if (!existsSync(file)) { writeFileSync(file, 'Qa' + randomBytes(12).toString('hex'), { mode: 0o600 }); execFileSync('ssh-keygen', ['-q', '-t', 'ed25519', '-N', '', '-C', 'pve-qa', '-f', key]); chmodSync(key, 0o600); }
  return { password: hide(readFileSync(file, 'utf8')), key, publicKey: readFileSync(key + '.pub', 'utf8').trim() };
}
const MEMORY = Number(process.env.PVE_QA_MEMORY || 3072);
export class Machine {
  constructor(id, n, host) { Object.assign(this, { id, n, host, ip: `10.77.0.${10 + n}`, second: `10.77.0.${50 + n}`, mac: `52:54:00:77:00:1${n}`, tap: 'pve' + id, disk: join(work, id + '.qcow2'), qmp: join(work, id + '.qmp') }); }
  get url() { return `https://${this.ip}:8006`; }
  get secondUrl() { return `https://${this.second}:8006`; }
  start(extra = [], log = 'serial') {
    // Detached: it outlives the step that started it. Its serial port is its log.
    const serial = join(out, `${this.id}-${log}.log`), errors = openSync(join(out, `${this.id}-qemu.log`), 'a');
    const vm = spawn('qemu-system-x86_64', ['-name', this.id, '-pidfile', join(work, this.id + '.pid'), '-machine', 'q35,accel=kvm', '-cpu', 'host', '-smp', '2', '-m', String(MEMORY), '-display', 'none', '-vga', 'std',
      '-drive', `file=${this.disk},if=virtio,format=qcow2,cache=unsafe,discard=unmap`, '-netdev', `tap,id=n,ifname=${this.tap},script=no,downscript=no`, '-device', `virtio-net-pci,netdev=n,mac=${this.mac}`,
      '-device', 'virtio-rng-pci', '-serial', 'file:' + serial, '-qmp', `unix:${this.qmp},server=on,wait=off`, ...extra], { stdio: ['ignore', errors, errors], detached: true });
    this.ended = new Promise(r => vm.on('exit', code => r(code))); vm.unref(); return vm;
  }
  // One question to QEMU itself.
  ask(execute, args) {
    return new Promise((resolve, reject) => {
      const line = connect(this.qmp); let rest = ''; line.setEncoding('utf8'); line.setTimeout(10_000, () => line.destroy(Error('qmp silent'))); line.on('error', reject);
      line.on('data', t => { const lines = (rest + t).split('\n'); rest = lines.pop(); for (const l of lines) { const m = JSON.parse(l); if (m.QMP) line.write('{"execute":"qmp_capabilities","id":"c"}\n'); else if (m.id === 'c') line.write(JSON.stringify({ execute, arguments: args, id: 'q' }) + '\n'); else if (m.id === 'q') { line.end(); m.error ? reject(Error(m.error.desc)) : resolve(m.return); } } });
      line.on('close', () => execute === 'quit' ? resolve() : reject(Error('qmp closed')));
    });
  }
  picture(name) { return this.ask('screendump', { filename: join(process.cwd(), out, `${this.id}-${name}.png`), format: 'png' }).catch(e => say(this.id, 'no picture:', e.message)); }
  // As if the plug were pulled, and until the process is gone.
  async off() { const pid = Number(readFileSync(join(work, this.id + '.pid'), 'utf8')); await this.ask('quit').catch(() => {}); await until(this.id + ' off', () => { try { process.kill(pid, 0); return false; } catch { return true; } }, { every: 50 }); }
  async ssh(command, { input, timeout = 120_000, allow = false } = {}) {
    const run = promisify(execFile)('ssh', ['-i', join(work, 'key'), '-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null', '-o', 'LogLevel=ERROR', '-o', 'ConnectTimeout=6', '-o', 'BatchMode=yes', 'root@' + this.ip, command], { timeout, maxBuffer: 32 << 20 });
    run.child.stdin.on('error', () => {}); run.child.stdin.end(input ?? '');
    try { return (await run).stdout; }
    catch (error) { if (allow) return `[exit ${error.code ?? error.signal}] ${error.stdout ?? ''}${error.stderr ?? ''}`; throw Error(`${this.id}$ ${command.slice(0, 200)}: exit ${error.code ?? error.signal}: ${(String(error.stderr ?? '') + String(error.stdout ?? '')).slice(-800)}`); }
  }
  // The same, shown in the log with its answer.
  async show(command, options) { const text = (await this.ssh(command, { allow: true, ...options })).trim(); say(`${this.id}$ ${command}\n${text.slice(0, 6000).replace(/^/gm, '        ')}`); return text; }
  async scp(from, to) { await this.ssh(`cat > ${to}`, { input: readFileSync(from) }); }
  // Proxmox answers a question of its own shell tool, and its web service listens (some seconds later: run 53151267534).
  async ready(limit = 240_000) {
    await until(this.id + ' ready', async () => (await this.ssh('pvesh get /nodes/localhost/status --output-format json > /dev/null && echo yes', { timeout: 20_000 })).includes('yes'), { limit, every: 1500 });
    await until(this.id + ' listens', () => new Promise((resolve, reject) => { const s = connect({ host: this.ip, port: 8006, timeout: 3000 }, () => { s.destroy(); resolve(true); }); s.on('error', reject); s.on('timeout', () => { s.destroy(); reject(Error('silent')); }); }), { limit, every: 200 });
  }
}
export const machines = { a: new Machine('a', 1, 'pve'), b: new Machine('b', 2, 'pve'), c: new Machine('c', 3, 'pve-c') };

export function network(list) {
  const sudo = (...a) => execFileSync('sudo', a, { stdio: ['ignore', 'inherit', 'inherit'] });
  sudo('ip', 'link', 'add', 'pveqa', 'type', 'bridge'); sudo('ip', 'addr', 'add', gateway + '/24', 'dev', 'pveqa'); sudo('ip', 'link', 'set', 'pveqa', 'up');
  for (const m of list) { sudo('ip', 'tuntap', 'add', 'dev', m.tap, 'mode', 'tap', 'user', String(process.getuid())); sudo('ip', 'link', 'set', m.tap, 'master', 'pveqa', 'up'); }
  // Docker lets the kernel filter what crosses a bridge, and drops it.
  try { sudo('sysctl', '-q', '-w', 'net.bridge.bridge-nf-call-iptables=0'); } catch { say('no bridge filter'); }
}
// From Proxmox's ISO to machines that answer. The ISO gets the one file its installer looks for (what Proxmox's own assistant
// writes), and every machine a small disk with its answers.
export async function install(iso, list) {
  const { password, publicKey } = secrets(), start = Date.now();
  writeFileSync(join(work, 'mode.toml'), 'mode = "partition"\npartition_label = "proxmox-ais"\n\n[http]\n');
  execFileSync('xorriso', ['-boot_image', 'any', 'keep', '-dev', iso, '-map', join(work, 'mode.toml'), '/auto-installer-mode.toml'], { stdio: 'pipe' });
  execFileSync('xorriso', ['-osirrox', 'on', '-indev', iso, '-extract', '/boot/linux26', join(work, 'linux26'), '-extract', '/boot/initrd.img', join(work, 'initrd.img')], { stdio: 'pipe' }); execFileSync('chmod', ['u+rw', join(work, 'linux26'), join(work, 'initrd.img')]);
  await Promise.all(list.map(async m => {
    writeFileSync(join(work, m.id + '.toml'), `[global]
keyboard = "en-us"
country = "us"
fqdn = "${m.host}.site-${m.id}.test"
mailto = "root@site-${m.id}.test"
timezone = "UTC"
root-password = "${password}"
root-ssh-keys = ["${publicKey}"]
reboot-mode = "power-off"

[network]
source = "from-answer"
cidr = "${m.ip}/24"
dns = "${gateway}"
gateway = "${gateway}"
filter.ID_NET_NAME_MAC = "*${m.mac.replaceAll(':', '')}"

[disk-setup]
filesystem = "ext4"
lvm.swapsize = 0
disk-list = ["vda"]
`);
    const answers = join(work, m.id + '-answers.img'); execFileSync('truncate', ['-s', '2M', answers]); execFileSync('mkfs.vfat', ['-n', 'PROXMOX-AIS', answers], { stdio: 'pipe' }); execFileSync('mcopy', ['-i', answers, join(work, m.id + '.toml'), '::answer.toml']);
    execFileSync('qemu-img', ['create', '-q', '-f', 'qcow2', m.disk, '40G']);
    m.start(['-no-reboot', '-kernel', join(work, 'linux26'), '-initrd', join(work, 'initrd.img'), '-append', 'ro ramdisk_size=16777216 rw splash=silent proxmox-start-auto-installer console=tty0 console=ttyS0,115200',
      '-drive', `file=${iso},if=none,id=cd,media=cdrom,readonly=on`, '-device', 'ide-cd,drive=cd', '-drive', `file=${answers},if=none,id=ans,format=raw,readonly=on`, '-device', 'qemu-xhci', '-device', 'usb-storage,drive=ans'], 'install');
    const done = await Promise.race([m.ended, sleep(15 * 60_000).then(() => 'late')]);
    if (done !== 0) { await m.picture('install'); throw Error(`${m.id}: the installer ended with ${done}`); }
    say(m.id, 'installed after', ((Date.now() - start) / 1000).toFixed(0), 's');
  }));
  await Promise.all(list.map(async m => { m.start(); await m.ready(); await settle(m); say(m.id, 'answers after', ((Date.now() - start) / 1000).toFixed(0), 's:', (await m.ssh('pveversion')).trim()); }));
}
async function settle(m) {
  const { publicKey } = secrets();
  // Its keys lie in /etc/pve, which a few steps take away: a second place. And the address its certificate does not name, now and after every start.
  await m.ssh(`install -d -m 700 /root/.ssh; cat > /root/.ssh/authorized_keys2; sed -i '/^iface vmbr0 inet static/a\\        post-up ip addr add ${m.second}/24 dev vmbr0 || true' /etc/network/interfaces; ip addr add ${m.second}/24 dev vmbr0 || true`, { input: publicKey + '\n' });
  // pveproxy's first start fails on a new machine and systemd starts it again (every run): what else has not come up is said here.
  say(m.id, 'its services:', (await m.ssh('timeout 90 systemctl is-system-running --wait; systemctl --failed --no-legend', { allow: true, timeout: 100_000 })).trim().replaceAll('\n', ' | '));
  // Nothing asks Proxmox's own package servers here.
  await m.ssh('systemctl disable --now pve-daily-update.timer apt-daily.timer apt-daily-upgrade.timer 2>/dev/null || true');
}

// The product's own setup script, as the admin console's command runs it (piped into python3, its questions on the terminal).
// Returns what the admin console would store, and the whole conversation.
export async function enroll(m, { address = '', origin = 'https://multitap.test', script, lang = 'en', args = '' } = {}) {
  script ??= renderProxmoxSetup(readFileSync(new URL('../../server/setup/proxmox.py', import.meta.url), 'utf8'), origin);
  await m.ssh('cat > /root/multitap-setup.py', { input: script });
  const password = randomBytes(12).toString('hex');
  const talk = spawn('ssh', ['-tt', '-i', join(work, 'key'), '-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null', '-o', 'LogLevel=ERROR', 'root@' + m.ip, `export NO_COLOR=1; cat /root/multitap-setup.py | python3 - --lang ${lang} ${args} ${address}; echo "[setup ended $?]"`]);
  let text = '', read = 0; const answers = [[/New integration ID[^\n]*: $/, '\n'], [/Create these\? \(y\/N\)[^\n]*: $/, 'y\n'], [/[Pp]assword: ?$/, password + '\n'], [/Renew with these settings\? \(y\/N\)[^\n]*: $/, 'y\n'], [/Proxmox web address \(not[^\n]*: $/, '\x03']];
  talk.stdout.setEncoding('utf8'); talk.stdout.on('data', t => { text += t; const open = text.slice(read); for (const [question, answer] of answers) if (question.test(open)) { read = text.length; talk.stdin.write(answer); break; } });
  const ended = await Promise.race([new Promise(r => talk.on('close', () => r(true))), sleep(120_000)]); if (!ended) talk.kill();
  const plain = text.replaceAll('\r', ''), lines = /^(MULTITAP-CONNECTION-V1:\n)([\s\S]*?)(\nEND-MULTITAP-CONNECTION)$/m, block = lines.exec(plain), shown = plain.replace(lines, '$1(the block)$3');
  return { text: shown, ended: /\[setup ended (\d+)\]/.exec(text)?.[1] ?? null, settings: block ? JSON.parse(Buffer.from(block[2].replace(/\s/g, ''), 'base64').toString('utf8')) : null };
}
export const rootPassword = () => secrets().password;
