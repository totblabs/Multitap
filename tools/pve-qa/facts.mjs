// node facts.mjs [section ...]: what the several-Proxmox design assumes of Proxmox, asked of real ones. A section that stops says so and the next one goes on;
// the exit code is the number of sections that stopped (and of setup scripts that failed). Each writes results/<section>.log.
import { randomUUID } from 'node:crypto'; import { readFileSync, writeFileSync, existsSync } from 'node:fs'; import { join } from 'node:path'; import { X509Certificate } from 'node:crypto'; import { connect as tlsConnect } from 'node:tls';
import { enroll, hide, logTo, machines, out, rootPassword, say, sleep, until, work } from './machines.mjs'; import { client, proxmox, see, wire } from './ask.mjs'; import { tinyLinux } from './tiny.mjs';
import { smbiosUuid, tokenMoves, validateProxmox } from '../../server/src/proxmox.mjs'; import { accessOf, readRights } from '../../server/src/proxmox-access.mjs'; import { findRegistered } from '../../server/src/proxmox-address.mjs';
const { a, b, c } = machines, file = join(work, 'state.json'), state = existsSync(file) ? JSON.parse(readFileSync(file, 'utf8')) : { settings: {}, uuid: {} }, keep = () => writeFileSync(file, JSON.stringify(state), { mode: 0o600 });
let stopped = 0; const S = state.settings, U = state.uuid, sections = {}, wanted = process.argv.slice(2); hide(rootPassword());
const config = async (m, vmid, node = m.host) => (await m.ssh(`cat /etc/pve/nodes/${node}/qemu-server/${vmid}.conf`));
const identity = async (m, vmid, node) => { const t = await config(m, vmid, node), line = k => new RegExp('^' + k + ': (.*)$', 'm').exec(t)?.[1] ?? null; return { smbios: smbiosUuid(line('smbios1') ?? ''), vmgenid: line('vmgenid'), net0: line('net0'), template: line('template') }; };
const compare = (name, was, is) => { const same = k => was[k] === is[k] ? 'SAME' : 'NEW'; say(`${name}: SMBIOS UUID ${same('smbios')}, vmgenid ${same('vmgenid')}, MAC ${same('net0')}  ${JSON.stringify(is)}`); return is; };
const leaf = (host, port = 8006) => new Promise((resolve, reject) => { const s = tlsConnect({ host, port, rejectUnauthorized: false }, () => { const x = s.getPeerX509Certificate(); s.end(); resolve(x); }); s.on('error', reject); });
const certificate = async (name, host) => { const x = await leaf(host); say(`certificate ${name} (${host}): subject ${x.subject.replaceAll('\n', ', ')}; names ${x.subjectAltName}; issuer ${x.issuer.replaceAll('\n', ', ')}; until ${x.validTo}; ${x.fingerprint256.slice(0, 23)}`); return x; };
const authority = async m => { const x = new X509Certificate(await m.ssh('cat /etc/pve/pve-root-ca.pem')); say(`CA of ${m.id}: ${x.subject.replaceAll('\n', ', ')} ${x.fingerprint256.slice(0, 23)}`); return x.fingerprint256; };
const create = async (m, vmid, { name = 'tiny-' + vmid, disk = true, more = '' } = {}) => { await m.ssh(`qm create ${vmid} --name ${name} --memory 64 --kvm 0 --cpu qemu64 --vga std --net0 virtio,bridge=vmbr0 ${disk ? '--scsi0 local-lvm:1' : ''} ${more}`); return identity(m, vmid); };
// A task to its end, looked at as the broker does.
const follow = async (config, answer, { limit = 300_000, every = 250, log = true } = {}) => { const start = performance.now(); let seen = ''; for (;;) { const t = await proxmox.task(config, answer.node, answer.task); if (t.status !== seen) { say(`   task ${answer.action ?? ''} ${t.status} ${t.exitStatus ?? ''} after ${Math.round(performance.now() - start)} ms`); seen = t.status; } if (t.status === 'stopped') { if (log) say('   its log:', await proxmox.taskLog(config, answer.node, answer.task)); return t; } if (performance.now() - start > limit) { say('   given up after', limit, 'ms'); return t; } await sleep(every); } };
const target = (vmid, node = 'pve') => ({ node, expectedUuid: U[vmid] });
const status = async (config, node, vmid) => { const s = await proxmox.vmStatus(config, node, vmid).catch(e => e.code); say('   state', s.status ?? s, s.uptimeSeconds ?? ''); return s; };

// ---- the product's setup script, and its certificates
sections.setup = async () => {
  for (const m of [a, b, c]) { await m.show('pveversion -v | head -4; ls -l /dev/kvm; nproc; free -m | sed -n 2p; cat /etc/pve/storage.cfg; grep -c . /etc/pve/priv/authorized_keys'); await certificate('of ' + m.id, m.ip); state.ca ??= {}; state.ca[m.id] = await authority(m); }
  for (const m of [a, b, c]) for (const pin of [false, true]) {
    const run = async () => { const r = await enroll(m, { address: pin ? m.secondUrl : '' }); say(`setup script on ${m.id}${pin ? ', given ' + m.secondUrl : ''}: ended ${r.ended}\n${r.text.replace(/^/gm, '        ')}`); return r; }; let r = await run();
    // It failed: that stays a failure of this run. What a person does next, run it again, shows whether the rest can be asked.
    if (!r.settings) { stopped++; say('SETUP SCRIPT FAILED on', m.id); await m.show("systemctl --failed --no-legend; pveum user list --output-format json; tail -15 /var/log/pveproxy/access.log; journalctl -n 40 --no-pager -u pveproxy -u pvedaemon -u pve-cluster -u pvestatd; uptime"); r = await run(); }
    if (!r.settings) throw Error('no connection block, twice'); hide(r.settings.secret); const stored = validateProxmox(r.settings); S[m.id + (pin ? '-pin' : '')] = stored; keep();
    say(`stored: ${stored.endpoint} ${stored.tokenId} until ${stored.expiresAt}, CA ${stored.ca ? new X509Certificate(stored.ca).subject.replaceAll('\n', ', ') : 'none'}, pin ${stored.fingerprint?.slice(0, 23) ?? 'none'}; its token may move to another address: ${tokenMoves(stored)}`);
    await client('tokenStatus', p => p.tokenStatus(stored)); await client('readRights', async p => { const rights = await readRights(p, stored); return { ...rights, access: accessOf(rights) }; }); await client('machineIndex', p => p.machineIndex(stored));
  }
  // When does the token expire? Asked by the token itself; and the product's renewal, on the Proxmox that has it and on the wrong one.
  const [user, name] = S.a.tokenId.split('!'), told = async () => say('Proxmox itself:', JSON.parse(await a.ssh(`pveum user token list ${user} --output-format json`)), JSON.parse(await a.ssh('pveum user list --output-format json')).filter(v => v.userid === user)), ends = async () => { for (const path of [`/access/users/${user}/token/${name}`, `/access/users/${user}/token`, `/access/users/${user}`, '/access/users', '/access/permissions']) await see(S.a, path, { name: 'the token about itself' }); };
  await told(); await ends(); for (const m of [b, a]) { const r = await enroll(m, { args: `--renew '${S.a.tokenId}'` }); say(`renewal of a's token on ${m.id}: ended ${r.ended}\n${r.text.replace(/^/gm, '        ')}`); } await told(); await client('tokenStatus after the renewal', p => p.tokenStatus(S.a));
  await see({ ...S.a, ca: '' }, '/version', { name: 'without the CA' }); await see({ ...S.a, endpoint: a.secondUrl }, '/version', { name: 'the CA at an address its certificate does not name' }); await see({ ...S['a-pin'], endpoint: a.url }, '/version', { name: 'the pin at the other address' });
  await see({ ...S.a, endpoint: b.url }, '/version', { name: "a's settings at b" });
  for (const m of [a, b]) { const i = await create(m, 100); U[m.id === 'a' ? 100 : 'b100'] = i.smbios; say(`${m.id}: VM 100`, i); } U[101] = (await create(a, 101)).smbios; keep();
  await client('machineIndex of a', p => p.machineIndex(S.a)); await client('machineIndex of b, pinned', p => p.machineIndex(S['b-pin'])); await client('a asked for b\'s VM 100', p => p.machineIdentity(S.a, 100, { node: 'pve', expectedUuid: U.b100 }));
};

// ---- power, tasks and the Console of one that has no operating system, and of one that has
sections.power = async () => {
  const C = S.a; await status(C, 'pve', 100);
  for (const action of ['shutdown', 'stop', 'reboot']) await client(action + ' while it is off', p => p.power(C, 100, action, target(100)));
  const go = async (vmid, action, more = {}) => { const r = await client(`${action} ${vmid}`, p => p.power(C, vmid, action, { ...target(vmid), ...more })); if (r.value) { const t = await follow(C, r.value, more); await status(C, 'pve', vmid); return { ...r.value, ...t }; } return r; };
  await client('consoleSnapshot while it is off', p => p.consoleSnapshot(C, 100, target(100)));
  const started = await go(100, 'start'); await client('start while it runs', p => p.power(C, 100, 'start', target(100)));
  await see(C, '/nodes/pve/qemu/100/status/current', { name: 'running' });
  const again = await see(C, '/nodes/pve/qemu/100/status/start', { method: 'POST', name: 'start, past our own look' }); if (again.status === 200) await follow(C, { node: 'pve', task: again.data, action: 'start again' });
  await client('consoleIdentity', p => p.consoleIdentity(C, 100, target(100))); const shot = await client('consoleSnapshot', p => p.consoleSnapshot(C, 100, target(100))); await client('agentPing', p => p.agentPing(C, 'pve', 100));
  if (shot.value) await client('openConsole', async p => { const { socket, password } = await p.openConsole(C, shot.value); const first = await new Promise((resolve, reject) => { socket.once('message', d => resolve(Buffer.from(d).toString('latin1'))); socket.once('error', reject); setTimeout(() => reject(Error('silent')), 8000); }); socket.terminate(); return { first, password: password.length + ' characters' }; });
  // No operating system: nobody hears the power button.
  const off = await client('shutdown 100 (no operating system)', p => p.power(C, 100, 'shutdown', target(100)));
  if (off.value) { await sleep(3000); await client('a second shutdown while the first waits', p => p.power(C, 100, 'shutdown', target(100))).then(r => r.value && follow(C, r.value, { limit: 20_000 })); await client('a reboot while it waits', p => p.power(C, 100, 'reboot', target(100))).then(r => r.value && follow(C, r.value, { limit: 20_000 })); await follow(C, off.value, { limit: 400_000, every: 500 }); await status(C, 'pve', 100); }
  const boot = await client('reboot 100 (no operating system)', p => p.power(C, 100, 'reboot', target(100))); if (boot.value) { await sleep(4000);
    const plain = await client('stop while the reboot waits', p => p.power(C, 100, 'stop', target(100))); if (plain.value) await follow(C, plain.value, { limit: 30_000 }); await status(C, 'pve', 100);
    await client('the reboot', () => follow(C, boot.value, { limit: 5000 })); }
  if ((await proxmox.vmStatus(C, 'pve', 100)).status === 'stopped') await go(100, 'start');
  const last = await client('shutdown 100', p => p.power(C, 100, 'shutdown', target(100))); if (last.value) { await sleep(3000); const over = await client('stop with overrule-shutdown', p => p.power(C, 100, 'stop', { ...target(100), overruleShutdown: true })); if (over.value) await follow(C, over.value, { limit: 60_000 }); await client('the shutdown', () => follow(C, last.value, { limit: 5000 })); await status(C, 'pve', 100); }
  await client('task nobody made', p => p.task(C, 'pve', started.task.replace(/^(UPID:pve:)[0-9A-F]{8}/, '$1000FFFFF'))); await client('task asked of a node that is not there', p => p.task(C, 'nowhere', started.task)); await client('malformed', p => p.task(C, 'pve', 'UPID:pve:x:'));
  // One that cannot start, and why.
  await a.ssh('qm create 109 --name cannot --memory 64 --kvm 0 --args "-nosuchoption"'); U[109] = (await identity(a, 109)).smbios; await go(109, 'start'); await a.ssh('qm set 109 --delete args && qm set 109 --lock backup'); await go(109, 'start'); await a.ssh('qm unlock 109 && qm set 109 --template 1 || true'); await client('a template', p => p.machineIdentity(C, 109, target(109))); await a.ssh('qm destroy 109', { allow: true });
  // One that hears it.
  U[104] = (await tinyLinux(a, 104)).uuid; keep();
  await go(104, 'start'); await sleep(45_000); await a.show('timeout 2 qm monitor 104 <<< "info status" | head -5'); await go(104, 'reboot', { limit: 240_000 }); await sleep(45_000); await go(104, 'shutdown', { limit: 240_000 }); await a.ssh('qm set 104 --kvm 1'); say('the same with the processor\'s own virtualization, two levels down:'); await go(104, 'start'); await sleep(15_000); await go(104, 'shutdown', { limit: 240_000 }); await a.ssh('qm stop 104; qm set 104 --kvm 0', { allow: true }); await client('consoleIdentity of one with args', p => p.consoleIdentity(C, 104, target(104)));
};

// ---- what Proxmox says of a VM that is not there
sections.absent = async () => {
  const C = S.a;
  for (const path of ['/nodes/pve/qemu/999/config?current=1', '/nodes/pve/qemu/999/status/current', '/nodes/nowhere/qemu/100/config?current=1', '/nodes/nowhere/qemu/100/status/current', '/nodes/pve/qemu/99/config', '/nodes/pve/tasks/UPID:pve:00000001:00000001:00000001:qmstart:100:root@pam:/status', '/nosuch']) await see(C, path);
  await see(C, '/nodes/pve/qemu/999/status/start', { method: 'POST' }); await client('inventory', p => p.inventory(C, { targets: [{ node: 'pve', vmid: 999, expectedUuid: randomUUID() }, { node: 'pve', vmid: 100, expectedUuid: U[100] }, { node: 'pve', vmid: 101, expectedUuid: U.b100 }, { node: 'nowhere', vmid: 104, expectedUuid: U[104] }] }));
  await client('locateMachines', p => p.locateMachines(C, [{ node: 'pve', vmid: 999, expectedUuid: randomUUID() }, { node: 'pve', vmid: 998, expectedUuid: U[100] }, { node: 'nowhere', vmid: 101, expectedUuid: U[101] }, { node: 'pve', vmid: 100, expectedUuid: U.b100 }]));
  // One without a UUID, one with none but zeros, a container.
  await a.ssh('qm create 107 --name blank --memory 64 --kvm 0 && qm set 107 --delete smbios1 && qm create 108 --name zero --memory 64 --kvm 0 --smbios1 uuid=00000000-0000-0000-0000-000000000000'); await a.show('cat /etc/pve/qemu-server/107.conf /etc/pve/qemu-server/108.conf'); await client('machineIndex', p => p.machineIndex(C)); await client('a VM without a UUID', p => p.machineIdentity(C, 107, { node: 'pve', expectedUuid: randomUUID() })); await a.ssh('qm destroy 107; qm destroy 108');
};

// ---- copies: does the SMBIOS UUID go along?
sections.copies = async () => {
  const was = await identity(a, 100); say('the original', was);
  await a.show('vzdump 100 --storage local --compress zstd --mode stop 2>&1 | tail -4'); const dump = (await a.ssh('ls /var/lib/vz/dump/vzdump-qemu-100-*.vma.zst')).trim();
  await a.ssh(`qmrestore ${dump} 110 --storage local-lvm`); compare('restored to VM 110 on the same Proxmox', was, await identity(a, 110)); U[110] = was.smbios;
  await a.ssh(`qmrestore ${dump} 111 --storage local-lvm --unique 1`); compare('restored to VM 111 with "unique"', was, await identity(a, 111));
  await a.ssh(`qmrestore ${dump} 100 --storage local-lvm --force 1`); compare('restored over itself (VM 100, force)', was, await identity(a, 100));
  const api = (await a.ssh(`pvesh create /nodes/pve/qemu --vmid 112 --archive ${dump} --storage local-lvm --unique 1 2>&1; while pvesh get /nodes/pve/tasks --source active --output-format json | grep -q qmrestore; do sleep 1; done`)).trim().slice(-300); say('as the web page asks it:', api); compare('restored through the API with "unique" (VM 112)', was, await identity(a, 112));
  const carried = await a.ssh(`base64 -w0 ${dump}`); await b.ssh('base64 -d > /var/lib/vz/dump/' + dump.split('/').pop(), { input: carried });
  const there = '/var/lib/vz/dump/' + dump.split('/').pop(); await b.ssh(`qmrestore ${there} 200 --storage local-lvm`); compare('restored on ANOTHER Proxmox (b, VM 200)', was, await identity(b, 200)); await b.ssh(`qmrestore ${there} 201 --storage local-lvm --unique 1`); compare('the same with "unique" (b, VM 201)', was, await identity(b, 201));
  await a.ssh('qm clone 101 120 --full 1'); compare('a full clone (101 to 120)', await identity(a, 101), await identity(a, 120));
  await a.ssh('qm clone 101 130 --full 1 && qm template 130'); const mould = await identity(a, 130); say('a template', mould); await a.ssh('qm clone 130 131'); compare('a linked clone of the template', mould, await identity(a, 131)); await a.ssh('qm clone 130 132 --full 1'); compare('a full clone of the template', mould, await identity(a, 132));
  await a.ssh('qm snapshot 101 one && qm set 101 --smbios1 uuid=' + randomUUID() + ' && qm rollback 101 one'); say('after a rollback to a snapshot VM 101 is', (await identity(a, 101)).smbios === U[101] ? 'the same' : 'ANOTHER');
  await client('machineIndex of a', p => p.machineIndex(S.a)); await client('locateMachines: VM 999 that carries the UUID two VMs have', p => p.locateMachines(S.a, [{ node: 'pve', vmid: 999, expectedUuid: U[100] }]));
  // Proxmox's own way from one Proxmox to another.
  await b.ssh('pveum user token add root@pam move --privsep 0 --output-format json').then(async t => { const fingerprint = (await leaf(b.ip)).fingerprint256, secret = hide(JSON.parse(t).value); await a.ssh('qm clone 101 140 --full 1'); const before = await identity(a, 140);
    await a.show(`qm remote-migrate 140 240 'host=${b.ip},apitoken=PVEAPIToken=root@pam!move=${secret},fingerprint=${fingerprint}' --target-bridge vmbr0 --target-storage local-lvm 2>&1 | tail -25`, { timeout: 300_000 }); const after = await identity(b, 240).catch(e => { say('not there:', e.message); return null; }); if (after) compare('moved by qm remote-migrate (a 140 to b 240)', before, after); await a.show('qm list'); });
  await client('findRegistered: a\'s desktops looked for at b', p => findRegistered({ proxmox: p, config: S.b, targets: [{ desktopId: 'one', node: 'pve', vmid: 100, expectedUuid: U[100] }, { desktopId: 'two', node: 'pve', vmid: 101, expectedUuid: U[101] }] })); await client('the same with its Host connected', p => findRegistered({ proxmox: p, config: S.b, targets: [{ desktopId: 'one', node: 'pve', vmid: 100, expectedUuid: U[100] }], connected: () => true }));
};

// ---- two VMs with one UUID, both running
sections.twins = async () => {
  for (const [m, vmid, C] of [[a, 100, S.a], [a, 110, S.a], [b, 200, S.b]]) { const r = await client(`start ${vmid} on ${m.id}`, p => p.power(C, vmid, 'start', { node: 'pve', expectedUuid: U[100] })); if (r.value) await follow(C, r.value, { log: false }); }
  await a.show('qm list'); await b.show('qm list'); await client('machineIndex of a', async p => (await p.machineIndex(S.a)).machines.get(U[100])); await sleep(11_000); await client('the same a round later', async p => (await p.machineIndex(S.a)).machines.get(U[100])); await client('machineIndex of b', async p => (await p.machineIndex(S.b)).machines.get(U[100]));
  await a.ssh('qm stop 100; qm stop 110; qm destroy 110; qm destroy 111; qm destroy 112'); await b.ssh('qm stop 200');
};

// ---- a token with rights on a pool, or on one VM
sections.pool = async () => {
  await a.ssh('pveum pool add desks && pveum pool modify desks --vms 100 && pveum role add QaPart --privs "VM.Audit VM.PowerMgmt VM.Console" && pveum user add part@pve && pveum acl modify /pool/desks --users part@pve --roles QaPart');
  const token = async (name, privsep = 1) => { const t = JSON.parse(await a.ssh(`pveum user token add part@pve ${name} --privsep ${privsep} --output-format json`)); return { ...S.a, tokenId: 'part@pve!' + name, secret: t.value }; };
  const look = async (name, C) => { await see(C, '/cluster/resources?type=vm', { name, pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status} pool ${v.pool ?? '-'}`) }); await see(C, '/access/permissions', { name }); await see(C, '/access/permissions?path=%2Fvms', { name }); await see(C, '/access/permissions?path=%2Fvms%2F100', { name });
    await client(name + ': accessOf', async p => { const r = await readRights(p, C); return { none: accessOf(r), registered: accessOf(r, [100]), other: accessOf(r, [101]) }; }); await client(name + ': machineIndex', p => p.machineIndex(C)); await client(name + ': 100', p => p.machineIdentity(C, 100, target(100))); await client(name + ': 101, not its own', p => p.machineIdentity(C, 101, target(101))); await see(C, '/nodes/pve/qemu/999/config', { name: name + ', a VM that is not there' }); await see(C, '/nodes/pve/qemu/101/status/current', { name: name + ', not its own' }); };
  const pool = await token('pool'); await look('a token without rights of its own', pool); await a.ssh("pveum acl modify /pool/desks --tokens 'part@pve!pool' --roles QaPart"); await look('a token for the pool', pool);
  await a.ssh('pveum pool modify desks --vms 101'); await see(pool, '/cluster/resources?type=vm', { name: 'after 101 joined the pool', pick: d => d.map(v => v.vmid) }); await a.ssh('pveum pool modify desks --vms 101 --delete 1');
  await a.ssh('pveum user add one@pve && pveum acl modify /vms/100 --users one@pve --roles QaPart'); const one = { ...S.a, tokenId: 'one@pve!qa', secret: JSON.parse(await a.ssh('pveum user token add one@pve qa --privsep 0 --output-format json')).value }; await look('a token for VM 100 alone', one);
  await a.ssh('pveum user add flat@pve && pveum acl modify /vms --users flat@pve --roles QaPart --propagate 0'); const flat = { ...S.a, tokenId: 'flat@pve!qa', secret: JSON.parse(await a.ssh('pveum user token add flat@pve qa --privsep 0 --output-format json')).value }; await look('a token for /vms that does not propagate', flat);
  const root = { ...S.a, tokenId: 'root@pam!qa', secret: JSON.parse(await a.ssh('pveum user token add root@pam qa --privsep 0 --output-format json')).value }; await look('a token of root', root); state.root = { secret: root.secret }; keep(); await client('tokenStatus of root\'s', p => p.tokenStatus(root)); await client('tokenStatus of the pool\'s', p => p.tokenStatus(pool));
};

// ---- tokens that no longer do
sections.tokens = async () => {
  const fresh = async (name, privs, expire = 0) => { await a.ssh(`pveum role add Qa-${name} --privs "${privs}" && pveum user add ${name}@pve && pveum acl modify /vms --users ${name}@pve --roles Qa-${name}`); return { ...S.a, tokenId: name + '@pve!qa', secret: JSON.parse(await a.ssh(`pveum user token add ${name}@pve qa --privsep 0 --expire ${expire} --output-format json`)).value }; };
  const ask = async (name, C) => { await see(C, '/cluster/resources?type=vm', { name, pick: d => d.map(v => v.vmid) }); await see(C, '/nodes/pve/qemu/100/status/current', { name, pick: d => d.status }); await client(name + ': one VM', p => p.machineIdentity(C, 100, target(100))); await client(name + ': readRights', async p => accessOf(await readRights(p, C), [100])); await client(name + ': machineIndex', p => p.machineIndex(C)); await client(name + ': tokenStatus', p => p.tokenStatus(C)); await client(name + ': start', p => p.power(C, 100, 'start', target(100))); };
  const good = await fresh('good', 'VM.Audit VM.PowerMgmt'); await see(good, '/cluster/resources?type=vm', { name: 'good', pick: d => d.length });
  await a.ssh('pveum user token modify good@pve qa --expire $(($(date +%s) + 2))'); await sleep(3500); await ask('expired token', good);
  await a.ssh('pveum user token modify good@pve qa --expire 0 && pveum user modify good@pve --expire $(($(date +%s) + 2))'); await sleep(3500); await ask('expired user', good); await a.ssh('pveum user modify good@pve --expire 0 --enable 0'); await ask('disabled user', good); await a.ssh('pveum user modify good@pve --enable 1'); await see(good, '/cluster/resources?type=vm', { name: 'good again', pick: d => d.length });
  await ask('wrong secret', { ...good, secret: randomUUID() }); await a.ssh('pveum user token remove good@pve qa'); await ask('deleted token', good); await a.ssh('pveum user delete good@pve'); await ask('deleted user', good);
  const looks = await fresh('looks', 'VM.Audit'); await ask('no VM.PowerMgmt', looks); await client('no VM.Console', p => p.consoleSnapshot(looks, 100, target(100))); await client('no guest agent right', p => p.agentPing(looks, 'pve', 100)); const acts = await fresh('acts', 'VM.PowerMgmt'); await ask('no VM.Audit', acts); await see(acts, '/nodes/pve/qemu/100/status/start', { method: 'POST', name: 'no VM.Audit: start on the wire' }).then(r => r.status === 200 && follow(S.a, { node: 'pve', task: r.data, action: 'start' })); await a.ssh('qm stop 100', { allow: true });
};

// ---- the datacenter's rule about tokens, new in 9.3: ours lasts 365 days
sections.policy = async () => {
  const before = await b.ssh('cat /etc/pve/datacenter.cfg'), rule = async text => { await b.ssh('cat > /etc/pve/datacenter.cfg', { input: before.trimEnd() + '\n' + text }); return (await b.show('pvesh get /cluster/options --output-format json')).includes('token-policy'); }, short = r => r.text.trim().split('\n').slice(-8).map(t => t.trim()).join(' | ');
  if (!await rule('token-policy: max-lifetime=2592000\n')) { say('this version has no such rule'); await rule(''); return; }
  let r = await enroll(b); say('setup script where a token lasts 30 days at most: ended', r.ended, short(r)); r = await enroll(b, { args: `--renew '${S.b.tokenId}'` }); say('renewal there: ended', r.ended, short(r)); await see(S.b, '/version', { name: 'the token made before the rule' });
  await rule('token-policy: disallow-expiry-extension=1\n'); r = await enroll(b, { args: `--renew '${S.b.tokenId}'` }); say('renewal where no token may be extended: ended', r.ended, short(r)); await b.show('pveum user list --output-format json; pveum user token list ' + S.b.tokenId.split('!')[0] + ' --output-format json'); await rule('');
};

// ---- one that does not answer: how long until we know, and until it is back
sections.silence = async () => {
  const C = S.b, path = '/nodes/pve/qemu/100/status/current', two = async name => { await see(C, path, { name }); await client(name, p => p.vmStatus(C, 'pve', 100)); await see(C, path, { name: name + ', again' }); };
  // Every 100 ms what a question gives, written down when it changes.
  const watch = (name, paths = ['/version', path, '/cluster/resources?type=vm', '/access/permissions?path=%2Fvms']) => { const start = performance.now(); let on = true; const rounds = paths.map(async p => { let last = ''; while (on) { const r = await wire(C, p, { timeout: 8000 }), rows = Array.isArray(r.data) ? ' ' + r.data.map(v => `${v.vmid}:${v.status}`).join(',') : p === path && r.data ? ' ' + r.data.status : '', now = (r.failed ?? r.status + ' "' + r.reason + '"') + rows; if (now !== last) { say(`   ${name} +${((performance.now() - start) / 1000).toFixed(2)} s ${p} -> ${now} (asked ${r.ms} ms)`); last = now; } await sleep(100); } }); return async () => { on = false; await Promise.all(rounds); }; };
  await two('as it should be');
  await b.ssh('systemctl stop pveproxy'); await two('pveproxy stopped'); let stop = watch('pveproxy started'); await b.ssh('systemctl start pveproxy'); await sleep(6000); await stop();
  stop = watch('pveproxy restarted'); await b.ssh('systemctl restart pveproxy'); await sleep(8000); await stop();
  await b.ssh('systemctl stop pvedaemon'); await two('pvedaemon stopped'); await see(C, '/nodes/pve/qemu/100/status/start', { method: 'POST', name: 'pvedaemon stopped' }); await client('power', p => p.power(C, 100, 'start', { node: 'pve', expectedUuid: U.b100 })); await b.ssh('systemctl start pvedaemon');
  await b.ssh('systemctl stop pvestatd'); await see(C, '/cluster/resources?type=vm', { name: 'pvestatd stopped', pick: d => d.map(v => `${v.vmid}:${v.status}`) }); await sleep(65_000); await see(C, '/cluster/resources?type=vm', { name: 'pvestatd stopped for a minute', pick: d => d.map(v => `${v.vmid}:${v.status}`) }); await b.ssh('systemctl start pvestatd');
  await b.ssh('systemctl stop pve-cluster'); await two('pve-cluster stopped'); await see(C, '/cluster/resources?type=vm', { name: 'pve-cluster stopped' }); await see(C, '/access/permissions?path=%2Fvms', { name: 'pve-cluster stopped' }); stop = watch('pve-cluster started'); await b.ssh('systemctl start pve-cluster'); await sleep(8000); await stop();
  await b.ssh('iptables -I INPUT -p tcp --dport 8006 -j DROP'); await two('port blocked without a word'); await b.ssh('iptables -D INPUT 1; iptables -I INPUT -p tcp --dport 8006 -j REJECT'); await two('port blocked with a refusal'); await b.ssh('iptables -D INPUT 1');
  await b.ask('stop'); await two('the machine stands still'); stop = watch('it goes on'); await b.ask('cont'); await sleep(5000); await stop();
  await b.ssh('qm set 100 --onboot 1'); await b.off(); await two('switched off'); await sleep(40_000); await two('switched off for a minute');
  stop = watch('switched on'); b.start([], 'serial-2'); await b.ready(); await sleep(25_000); await stop();
  stop = watch('restarted'); await b.ssh('systemctl reboot', { allow: true }); await sleep(20_000); await b.ready(); await sleep(15_000); await stop();
};

// ---- a cluster: made, joined, a node away, a node taken out again
sections.cluster = async () => {
  const look = async name => { for (const [who, at] of [['a', a], ['a-pin', a], ['c', c], ['c-pin', c]]) await see(S[who], '/cluster/resources?type=vm', { name: `${name}: ${who}'s settings`, pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status}`) }); };
  const across = async name => { await see({ ...S.a, endpoint: c.url }, '/cluster/resources?type=vm', { name: `${name}: a's token and CA at c's address`, pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status}`) }); await see({ ...S.c, endpoint: a.url }, '/cluster/resources?type=vm', { name: `${name}: c's token and CA at a's address`, pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status}`) }); };
  const faces = async name => { const r = {}; for (const m of [a, c]) { r[m.id] = (await certificate(`${name}: ${m.id}`, m.ip)).fingerprint256; r[m.id + 'ca'] = await authority(m); } return r; };
  const gaps = (who, C) => { let on = true, last = '', start = performance.now(); const run = (async () => { while (on) { const r = await wire(C, '/nodes/pve/qemu/100/status/current', { timeout: 8000 }), now = r.failed ?? `${r.status} "${r.reason}"`; if (now !== last) { say(`   ${who} +${((performance.now() - start) / 1000).toFixed(2)} s -> ${now} (asked ${r.ms} ms)`); last = now; } await sleep(100); } })(); return async () => { on = false; await run; }; };
  const before = await faces('before'); await look('before');
  let stop = gaps('a while the cluster is made', S.a); await a.show('pvecm create lab 2>&1 | tail -8'); await sleep(4000); await stop(); await look('made'); const made = await faces('made'); say('a: certificate', made.a === before.a ? 'the same' : 'ANOTHER', ', CA', made.aca === before.aca ? 'the same' : 'ANOTHER');
  // A node may join only without VMs of its own.
  await c.ssh('qm create 300 --name its-own --memory 64 --kvm 0'); const print = (await leaf(a.ip)).fingerprint256, join = () => c.show(`pvesh create /cluster/config/join --hostname ${a.ip} --fingerprint ${print} --password '${rootPassword()}' 2>&1 | tail -25`, { timeout: 180_000 }); await join(); await c.ssh('qm destroy 300', { allow: true });
  stop = gaps('a while c joins', S.a); const stopC = gaps('c while it joins', { ...S.c }); await join(); await until('two nodes', async () => /Quorate:\s+Yes/.test(await c.ssh('pvecm status', { allow: true })) && /Nodes:\s+2/.test(await c.ssh('pvecm status', { allow: true })), { limit: 90_000 }); await sleep(8000); await stop(); await stopC();
  await a.show('pvecm status; pvecm nodes'); const joined = await faces('joined'); say('a: certificate', joined.a === before.a ? 'the same' : 'ANOTHER', ', CA', joined.aca === before.aca ? 'the same' : 'ANOTHER', '; c: certificate', joined.c === before.c ? 'the same' : 'ANOTHER', ', CA', joined.cca === before.cca ? 'the same' : joined.cca === joined.aca ? "a's" : 'ANOTHER');
  await look('joined'); await across('joined'); await c.show('pveum user list --output-format json; pveum user token list part@pve 2>&1 | tail -5; ls /etc/pve/nodes /etc/pve/nodes/*/qemu-server');
  const inside = await enroll(c); say('setup script on c inside the cluster: ended', inside.ended, inside.settings?.endpoint, inside.settings ? '' : inside.text); if (inside.settings) { hide(inside.settings.secret); S.c2 = validateProxmox(inside.settings); keep(); await see({ ...S.c2, endpoint: a.url }, '/cluster/resources?type=vm', { name: "c's new token at a's address", pick: d => d.map(v => `${v.node}/${v.vmid}`) }); }
  // A VM on the other node.
  U[301] = (await c.ssh('qm create 301 --name over-there --memory 64 --kvm 0 && cat /etc/pve/qemu-server/301.conf').then(t => smbiosUuid(/^smbios1: (.*)$/m.exec(t)[1]))); U[103] = (await create(a, 103, { disk: false })).smbios; keep();
  for (const path of ['/nodes/pve-c/qemu/301/config?current=1', '/nodes/pve-c/qemu/301/status/current', '/nodes/pve/qemu/301/config?current=1', '/nodes/pve/qemu/301/status/current', '/nodes/pve-c/qemu/100/config?current=1']) await see(S.a, path, { name: 'asked of a' });
  const r = await client('start 301 (on c) through a', p => p.power(S.a, 301, 'start', target(301, 'pve-c'))); if (r.value) await follow(S.a, r.value);
  await client('consoleSnapshot of 301 through a', p => p.consoleSnapshot(S.a, 301, target(301, 'pve-c'))).then(s => s.value && client('openConsole of 301 through a', async p => { const { socket } = await p.openConsole(S.a, s.value); const first = await new Promise((resolve, reject) => { socket.once('message', d => resolve(Buffer.from(d).toString('latin1'))); socket.once('error', reject); socket.once('close', () => reject(Error('closed'))); setTimeout(() => reject(Error('silent')), 8000); }); socket.terminate(); return first; }));
  await a.show('qm migrate 103 pve-c 2>&1 | tail -4'); await client('103 asked where it was', p => p.machineIdentity(S.a, 103, target(103))); await see(S.a, '/nodes/pve/qemu/103/status/current', { name: 'moved away' }); await client('locateMachines', p => p.locateMachines(S.a, [{ node: 'pve', vmid: 103, expectedUuid: U[103] }, { node: 'pve', vmid: 301, expectedUuid: U[100] }])); await client('findRegistered', p => findRegistered({ proxmox: p, config: S.a, targets: [{ desktopId: 'moved', node: 'pve', vmid: 103, expectedUuid: U[103] }] }));
  // That node is switched off: two nodes, so the other one has no majority any more.
  await c.off(); const away = ['/nodes/pve-c/qemu/301/config?current=1', '/nodes/pve-c/qemu/301/status/current']; for (let i = 0; i < 2; i++) for (const path of away) await see(S.a, path, { name: 'c just went off' });
  await see(S.a, '/cluster/resources?type=vm', { name: 'c just went off', pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status}`) }); await sleep(20_000); await see(S.a, away[0], { name: 'c off for a while' }); await client('its VM', p => p.machineIdentity(S.a, 301, target(301, 'pve-c'))); await client('its task', p => p.task(S.a, 'pve-c', r.value?.task ?? 'UPID:pve-c:0:0:0:x:')); await see(S.a, '/cluster/resources?type=vm', { name: 'c off for a while', pick: d => d.map(v => `${v.node}/${v.vmid} ${v.status}`) }); await client('machineIndex', p => p.machineIndex(S.a)); await client('locateMachines', p => p.locateMachines(S.a, [{ node: 'pve', vmid: 999, expectedUuid: U[103] }, { node: 'pve', vmid: 103, expectedUuid: U[103] }]));
  await see(S.a, '/nodes/pve/qemu/100/status/current', { name: "a's own VM", pick: d => d.status }); const alone = await client('start of a\'s own VM without a majority', p => p.power(S.a, 100, 'start', target(100))); if (alone.value) await follow(S.a, alone.value); await see(S.a, '/access/permissions?path=%2Fvms', { name: 'without a majority' });
  await a.show('pvecm expected 1; sleep 2; pvecm status | grep -i quor'); const now = await client('the same after "pvecm expected 1"', p => p.power(S.a, 100, 'start', target(100))); if (now.value) await follow(S.a, now.value); await a.ssh('qm stop 100', { allow: true });
  // It comes back, and is then taken out the way Proxmox writes it down ("Separate a Node Without Reinstalling").
  stop = gaps('c while it starts', { ...S.a, endpoint: c.url }); c.start([], 'serial-2'); await c.ready(); await sleep(5000); await stop(); await look('c back'); await across('c back');
  await c.show('systemctl stop pve-cluster corosync; pmxcfs -l; rm /etc/pve/corosync.conf; rm -r /etc/corosync/*; killall pmxcfs; sleep 2; systemctl start pve-cluster; sleep 3; ls /etc/pve/nodes; ls /etc/pve/nodes/*/qemu-server'); await a.show('pvecm expected 1; sleep 1; pvecm delnode pve-c; pvecm status | tail -12; ls /etc/pve/nodes /etc/pve/nodes/*/qemu-server'); await c.ready(); await sleep(12_000);
  const apart = await faces('apart'); say('c: certificate', apart.c === joined.c ? 'as in the cluster' : apart.c === before.c ? 'as before the cluster' : 'ANOTHER', ', CA', apart.cca === joined.aca ? "a's" : apart.cca === before.cca ? 'its own of before' : 'ANOTHER'); await look('apart'); await across('apart');
  const C2 = { ...S.a, endpoint: c.url }; await client('machineIndex of c, apart, with a\'s token', p => p.machineIndex(C2)); await client('machineIndex of a, apart', p => p.machineIndex(S.a)); await see(C2, '/nodes/pve/qemu/100/config?current=1', { name: "a's VM asked of c", pick: d => d.smbios1 }); await see(C2, '/nodes/pve/qemu/100/status/current', { name: "a's VM asked of c", pick: d => d.status }); await see(S.a, '/nodes/pve-c/qemu/301/config?current=1', { name: "c's VM asked of a", pick: d => d.smbios1 });
  await c.show('rm -r /etc/pve/nodes/pve'); await a.show('rm -r /etc/pve/nodes/pve-c'); await sleep(12_000); await look('apart and tidied'); await across('apart and tidied'); await a.show('pveversion; qm list'); await c.show('qm list');
};

for (const [name, run] of Object.entries(sections)) {
  if (wanted.length && !wanted.includes(name)) continue; logTo(name); const start = performance.now(); say(`==== ${name}`);
  try { await run(); say(`==== ${name} over after ${((performance.now() - start) / 1000).toFixed(0)} s`); } catch (error) { stopped++; say(`==== ${name} STOPPED after ${((performance.now() - start) / 1000).toFixed(0)} s: ${error.stack}`); } keep(); if (name === 'setup' && !S['c-pin']) break;
}
logTo('rig'); for (const m of [a, b, c]) { await m.show('systemctl --failed --no-legend; uptime').catch(e => say(m.id, e.message)); writeFileSync(join(out, m.id + '-journal.log'), await m.ssh('journalctl --no-pager -o short-precise -u pveproxy -u pvedaemon -u pve-cluster -u pvestatd -u corosync -p info | tail -1500', { allow: true }).catch(e => e.message)); }
process.exit(stopped);
