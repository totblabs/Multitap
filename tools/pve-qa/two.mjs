// What the several-Proxmox jobs (job-several-<n>.mjs) share: the product's whole server with a database of its own, two real Proxmox servers that look alike
// (node `pve`, VM 104 on both), stand-in Hosts and an ordinary account. Every check stands by itself; a case that stops says so and the next one goes on.
import { createHash } from 'node:crypto'; import { createRequire } from 'node:module'; import { join } from 'node:path'; import { DatabaseSync } from 'node:sqlite';
import { enroll, hide, logTo, machines, say, sleep, until } from './machines.mjs'; import { Server, check as plain, secret } from './server.mjs'; import { tinyLinux, tinyReady } from './tiny.mjs';
const { WebSocket } = createRequire(new URL('../../server/package.json', import.meta.url))('ws');
export const { a, b } = machines, both = [a, b], api = '/proxmox/connections';
export const code = r => r.body?.error?.code ?? r.status, short = r => (r.status < 300 ? r.status : [r.status, r.body?.error?.code, r.body?.error?.details].filter(v => v !== undefined));
const counts = new Map(); let now = '-';
export const check = (what, good, seen) => { const c = counts.get(now) ?? counts.set(now, { passed: 0, failed: 0 }).get(now); c[good ? 'passed' : 'failed']++; plain(what, good, seen); return !!good; };
export async function theCase(name, run) { now = name; say(`==== ${name}`); const began = Date.now(); try { await run(); } catch (error) { check('the case came to its end', false, error.stack?.slice(0, 1200)); } say(`==== ${name} over after ${((Date.now() - began) / 1000).toFixed(0)} s`); now = '-'; }
// A log everybody can read is told numbers only.
export function finish() { let failed = 0, n = 0; for (const [name, c] of counts) { failed += c.failed; process.stdout.write(`case ${++n}: ${c.passed} passed, ${c.failed} failed\n`); say(`TOTAL ${name}: ${c.passed} passed, ${c.failed} failed`); } process.exit(failed ? 1 : 0); }

// What Proxmox itself says of a VM: on or off, which process, and every task there ever was for it.
export async function look(m, vmid) {
  const t = await m.ssh(`qm status ${vmid}; p=$(cat /run/qemu-server/${vmid}.pid 2>/dev/null); [ -n "$p" ] && [ -d /proc/$p ] && echo "pid $p $(cut -d' ' -f22 /proc/$p/stat)"; echo; pvesh get /nodes/pve/tasks --vmid ${vmid} --source all --limit 500 --output-format json`, { allow: true });
  const tasks = JSON.parse(/^\[.*$/ms.exec(t)?.[0] ?? '[]').sort((x, y) => x.starttime - y.starttime).map(v => `${v.type}${v.status && v.status !== 'OK' ? ' (' + v.status + ')' : ''} by ${v.user.replace(/^multitap-[0-9a-f]+/, 'multitap')}`);
  return { status: /^status: (\w+)/.exec(t)?.[1] ?? 'not there', process: /^pid (.*)$/m.exec(t)?.[1] ?? null, tasks };
}
export const untouched = async (what, m, vmid, before) => { const after = await look(m, vmid); check(`${what}: VM ${vmid} on ${m.id} was not touched`, JSON.stringify(after) === JSON.stringify(before), { status: after.status, process: after.process, tasks: after.tasks }); return after; };

export class Two {
  // The server, its first administrator, an ordinary account; VM 104 on both, running.
  static async begin(job, { vms = [[a, 104], [b, 104]], start = vms } = {}) {
    logTo('job-' + job); const t = new Two(); t.uuid = new Map(); t.settings = new Map(); t.hosts = new Map();
    await Promise.all(both.map(async m => { for (const [on, vmid, options] of vms) if (on === m) t.uuid.set(m.id + vmid, (await tinyLinux(m, vmid, { name: `vm-${vmid}-of-${m.id}`, disk: true, ...options })).uuid); for (const [on, vmid] of start) if (on === m) await m.ssh('qm start ' + vmid); }));
    say('VMs', Object.fromEntries(t.uuid)); const s = t.s = await new Server().start(); await s.firstAdministrator();
    t.script = await (await fetch(s.origin + '/setup/proxmox.py')).text(); const told = (await t.inventory()).proxmox;
    say('the server is there; its page tells the sum of the setup script it serves:', told.setupScriptSha256 === createHash('sha256').update(t.script).digest('hex')); return t;
  }
  async setup(m, { address = '', args = '' } = {}) {
    for (let again = 0; ; again++) { const r = await enroll(m, { script: this.script, address, args }); if (args) return r; if (r.settings) { hide(r.settings.secret); return r.settings; } check(`setup script on ${m.id}`, false, r.text.slice(-400)); if (again) throw Error('no connection block'); }
  }
  inventory() { return this.s.ok(this.s.admin('/inventory'), 'inventory'); }
  async connections() { return (await this.inventory()).proxmoxConnections; }
  async connection(n) { return (await this.connections()).find(c => c.connection === n); }
  async told() { return (await this.connections()).map(c => `${c.connection} ${c.name ?? '-'}: ${c.off ? 'off ' : ''}${c.state}${c.errorCode ? ' ' + c.errorCode : ''}${c.certificateFailure ? ' certificate ' + c.certificateFailure.kind : ''}, ${c.desktopCount} desktops, sees ${c.vmAccess}, power ${c.powerPrivilege}`); }
  version() { const db = new DatabaseSync(join(this.s.data, 'broker.sqlite'), { readOnly: true }); try { return db.prepare('PRAGMA user_version').get().user_version; } finally { db.close(); } }
  async first() { const { revision } = (await this.inventory()).proxmox, r = await this.s.admin('/proxmox', 'PUT', { ...this.settings.get(a) ?? this.settings.set(a, await this.setup(a)).get(a), revision }); check('the first connection is saved', r.status === 200, short(r)); const sync = await this.sync(1); check('and read', sync.status === 200 && (await this.connection(1)).state === 'ok', short(sync)); return r; }
  async second(names = { name: 'Site B', firstName: 'Site A' }) { const r = await this.s.admin(api, 'POST', { ...names, ...this.settings.get(b) ?? this.settings.set(b, await this.setup(b)).get(b) }); check('the second connection', r.status === 201 && r.body.connection === 2 && r.body.checked === true && r.body.errorCode === null, [r.status, r.body?.connection, r.body?.checked, r.body?.errorCode ?? r.body?.error]); return r; }
  // What a check of it says: its own code, whether the answer is an error or a list that could not be read.
  async checked(n) { const r = await this.sync(n), c = await this.connection(n); return { status: r.status, ms: r.ms, code: c.errorCode, state: c.state, failure: c.certificateFailure?.kind ?? null }; }
  sync(n) { return this.s.admin(`${api}/${n}/sync`, 'POST', {}); }
  put(n, input) { return this.s.admin(`${api}/${n}`, 'PUT', input); }
  // An account with the rights an administrator ticks, its own password, and its app.
  async worker() {
    const first = secret(12), own = secret(12), s = this.s; await s.ok(s.admin('/users', 'POST', { username: 'worker', password: first, passwordConfirmation: first, role: 'user' }), 'account'); await s.ok(s.ask('/api/v1/auth/password/initial', 'POST', { username: 'worker', password: first, newPassword: own, passwordConfirmation: own }), 'its own password');
    this.theirs = hide((await s.ok(s.ask('/api/v1/auth/login', 'POST', { username: 'worker', password: own }), 'sign-in')).sessionToken); this.workerId = (await s.ok(s.admin('/users'), 'users')).users.find(u => u.username === 'worker').id;
  }
  async give(desktops) { const r = await this.s.admin('/assignments/batch', 'PUT', { username: 'worker', expectedAccountId: this.workerId, assignments: desktops.map(desktopId => ({ desktopId, clipboardPolicy: { textToRemote: true, textToLocal: true, filesToRemote: true, filesToLocal: false }, devicePolicy: { drives: true, printers: false, usbDevices: true, smartCards: false, serialPorts: false } })) }); check('assigned', r.status === 200, short(r)); }
  async rights(desktopId) { return (await this.s.ok(this.s.admin('/users/worker'), 'account')).user.assignments.find(v => v.desktopId === desktopId); }
  async theirList() { return (await this.s.ok(this.s.ask('/api/v1/desktops', 'GET', undefined, { Authorization: 'Bearer ' + this.theirs }), 'their desktops')).desktops; }
  async row(id) { return (await this.inventory()).desktops.find(d => d.id === id); }
  // What an app is told of it.
  async inApp(id) { const d = await this.listed(id); return d ? { power: d.powerState, error: d.powerError, stale: d.powerStale, busy: d.powerBusy, connected: d.host?.connected } : 'not in the list'; }
  async listed(id) { return (await this.s.ok(this.s.app('/desktops'), 'desktops')).desktops.find(d => d.id === id); }
  // The Host of a VM that runs, let in as the page does it.
  async host(m, vmid, { connection } = {}) {
    const h = await this.s.hostAsks({ machineUuid: this.uuid.get(m.id + vmid), hostname: `QA-${m.id.toUpperCase()}${vmid}` }), found = await until(h.hostname + ' is found', async () => { const q = await this.s.request(h); this.readAt = Date.now(); return q?.vmLookup?.state === 'matched' && q.vmLookup; }, { limit: 90_000, every: 1000 });
    const r = await this.s.admin(`/hosts/requests/${h.id}/approve`, 'POST', { ...(connection ? { connection } : {}), node: found.vm.node, vmid: found.vm.vmid, serverMatch: true, acknowledgeCode: true }); check(`${h.hostname} is let in`, r.status === 200 && found.vm.vmid === vmid && (!connection || found.vm.connection === connection), [short(r), found.vm]);
    await h.settled(); h.desktop = h.credentials.desktopId; await h.stay(); this.hosts.set(h.desktop, h); return h;
  }
  // The same of a machine that no Proxmox shows as a VM.
  async pc(machineUuid, hostname, name) {
    const h = await this.s.hostAsks({ machineUuid, hostname }), q = await until(hostname + ' was looked for', async () => { const q = await this.s.request(h); this.readAt = Date.now(); return q?.localPcRegistration?.allowed && q.vmLookup?.state === 'not_found' && q; }, { limit: 60_000, every: 1000 });
    const r = await this.s.admin(`/hosts/requests/${h.id}/approve-pc`, 'POST', { name, acknowledgeCode: true, acknowledgeUnlinked: true }); check(`${hostname} is let in as a local PC`, r.status === 200, [short(r), q.vmLookup]); await h.settled(); h.desktop = h.credentials.desktopId; await h.stay(); this.hosts.set(h.desktop, h); return h;
  }
  async candidates(id) { try { return await this.s.ok(this.s.admin('/desktops/vm-candidates' + (id ? '?id=' + id : '')), 'candidates'); } finally { this.readAt = Date.now(); } }
  // "Proxmox에서 찾기", pressed once: the server reads Proxmox again when its last read began 5 s ago or longer. What is left of those 5 s is waited for before
  // the question, and the name of the check says so. (Reads come from this question and from the list of new Hosts; a check of a connection reads too when there
  // is a local PC, so where one is registered this is not to be used right after `sync`.) good: what the first answer has to say.
  async firstQuestion(what, id, good, tell) {
    const left = 5000 - (Date.now() - (this.readAt ?? 0)), waited = left > 0; if (waited) await sleep(left + 100); const found = await this.candidates(id); check(`${what} at the first question${waited ? `, asked 5 s after the last read (waited ${(left / 1000).toFixed(1)} s)` : ''}`, good(found.candidates[0], found), tell ? tell(found) : found); return found;
  }
  link(id, input) { return this.s.admin(`/desktops/${id}/link-vm`, 'POST', input); }
  // The Console as an app opens it, up to the size of its screen. during: what is asked while it is open.
  async console(h, during = () => {}) {
    const r = await this.s.app(`/desktops/${h.desktop}/console-sessions`, 'POST', {}); if (r.status !== 201) return { refused: short(r) };
    const { id, ticket, relayPath } = r.body.consoleSession, ws = new WebSocket(this.s.origin.replace('http', 'ws') + relayPath, { headers: { Authorization: 'Bearer ' + this.s.token } }), texts = []; let got = Buffer.alloc(0), ended = null; hide(ticket);
    ws.on('message', (data, binary) => { if (binary) got = Buffer.concat([got, data]); else texts.push(JSON.parse(data)); }); ws.on('close', (code, why) => { ended = [code, String(why)]; }); ws.on('error', e => { ended = [e.message]; });
    const take = async n => { await until(`${n} bytes of the Console`, () => { if (ended) throw Error(JSON.stringify(ended)); return got.length >= n; }, { limit: 15_000, every: 20 }); const part = got.subarray(0, n); got = got.subarray(n); return part; };
    try {
      await until('the line', () => ws.readyState === 1 || ended, { limit: 10_000, every: 20 }); ws.send(JSON.stringify({ type: 'console-auth', ticket })); await take(12); ws.send(Buffer.from('RFB 003.008\n')); await take((await take(1))[0]); ws.send(Buffer.from([1])); await take(4); ws.send(Buffer.from([1]));
      const head = await take(24), name = String(await take(head.readUInt32BE(20))); return { name, size: `${head.readUInt16BE(0)}x${head.readUInt16BE(2)}`, during: await during() };
    } catch (e) { return { failed: e.message, texts, ended }; } finally { ws.close(); await sleep(1500); }
  }
  // One press of a button in the app, until the real VM is as it should be. others: VMs nobody may have touched.
  async press(h, m, vmid, action, others = []) {
    const before = []; for (const [om, ov] of others) before.push(await look(om, ov)); const was = await look(m, vmid), want = action === 'start' || action === 'reboot' ? 'running' : 'stopped', began = performance.now();
    const sent = await this.s.app(`/desktops/${h.desktop}/power`, 'POST', { action }); if (!check(`${action}: taken`, sent.status === 202, [short(sent), Math.round(performance.now() - began) + ' ms'])) return false;
    if (want === 'stopped' || action === 'reboot') void (async () => { await until('off', async () => !(await m.ssh(`qm status ${vmid}`, { allow: true })).includes('running') || (action === 'reboot' && (await look(m, vmid)).process !== was.process), { limit: 90_000, every: 300 }).catch(() => {}); await h.go(); if (action === 'reboot') setTimeout(() => void h.stay().catch(() => {}), 2000); })();
    const end = await until(action + ' is over', async () => { const t = (await this.s.app(`/desktops/${h.desktop}/power/tasks/${sent.body.powerTask.id}`)).body?.powerTask; return t?.status === 'stopped' && t; }, { limit: 150_000 }).catch(e => ({ exitStatus: e.message })), took = Math.round(performance.now() - began);
    const good = await until('Proxmox says ' + want, async () => { const is = await look(m, vmid); return is.status === want && (action !== 'reboot' || is.process !== was.process) && is; }, { limit: 30_000 }).catch(() => look(m, vmid)), mine = good.tasks.slice(was.tasks.length);
    check(`${action}: the right VM did it`, good.status === want && end.exitStatus === 'OK' && good.process !== was.process && mine.length >= 1, { task: end.exitStatus, ms: took, status: good.status, 'new tasks': mine });
    for (const [i, [om, ov]] of others.entries()) await untouched(action, om, ov, before[i]);
    if (want === 'running') { await h.stay(); await tinyReady(m, vmid, h.log ?? vmid); } return true;
  }
  async end() { for (const h of this.hosts.values()) h.stop(); await this.s.stop(); finish(); }
}
// How long it takes, n times, every `gap` ms.
// limit: none may take longer; once: but for one (the design lets the first look at a Proxmox that has gone silent wait 3 s).
export async function times(name, ask, { n = 15, gap = 200, limit, once } = {}) { const ms = [], bad = []; for (let i = 0; i < n; i++) { const start = performance.now(), r = await ask(); ms.push(Math.round(performance.now() - start)); if (r.status >= 300) bad.push(code(r)); await sleep(gap); } const sorted = [...ms].sort((x, y) => x - y), seen = { first: ms[0], median: sorted[n >> 1], longest: sorted.at(-1), ...(once ? { second: sorted.at(-2) } : {}), ...(bad.length ? { refused: bad } : {}) }; if (limit) check(`${name}: under ${limit} ms${once ? ', but one' : ''}`, (once ? seen.second < limit && seen.longest < once : seen.longest < limit) && !bad.length, seen); else say(name, seen); return seen; }
