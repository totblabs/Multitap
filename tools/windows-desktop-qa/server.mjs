// The real broker code for a Host installed on this Windows (run.ps1): one made-up VM whose machine UUID is this
// machine's, an administrator who approves the Host's connection request, and an account the desktop is assigned to.
// Memory database, throwaway accounts, loopback only.
//   node server.mjs <public origin> <this machine's SMBIOS UUID> [control port] [line]
// The control port (loopback only) answers GET /state, GET /events (what the app reported), POST /approve, POST /cut (every client socket), POST /cut-host, POST /cut-tracks
// and POST /restart?away=<ms>: the server stops as a process told to, is away for so long, and the next one starts (restart-resume-v1).
// With "line" the address goes on taking connections meanwhile and ends them, as a proxy without its server does. With &closed=1 nothing
// is there: Windows refuses the connection, as for a server without a proxy.
// PROBE_DOWNLOADS: a folder with releases.json and the Host installer in it. POST /update?version=<x.y.z> asks for the update of every
// Host as the administrator's button does, GET /update says how far it is and when it got there. With &via=app the request is the one
// the apps send from "Host 일괄 업데이트": an administrator signed in to the app names the desktops in one request (host-update-batch-v1).
// With &via=auto nothing is asked for: the administrator turns "Host 자동 업데이트" on and the server asks by itself when nobody has
// been connected for its idle time (host-auto-update-v1); GET /update then also says where that stands and when the desktop was last watched.
// POST /wake (wake-relay-v1): this server sends no wake packet itself, as a Docker install. A made-up PC that is off, on the network the
// real Host named, is started as an administrator's app does it: the real Host must send the packets. Listeners on this machine's own
// addresses (UDP port 9) say how many of them Windows gave back to a program here.
// POST /second (desktop-drag-v1): a second desktop, a stand-in (second-desktop.mjs), for the same account; GET /second says what was dropped
// on it and what its own drags carry.
// With "line" everything but the Host's and the administrator's own connections goes over a line that can be made bad: POST /line/<name>, GET /line (line.mjs).
// PROBE_CONSOLE=1: the made-up Proxmox also names its VM's own display, for the start of a stream and for a Console (lock-screen.ps1 -LockVm).
// PROBE_PC=1: this machine is no VM the server knows but a PC the administrator approves as one ("local PC";
// lock-screen.ps1, tools/win11-qa/job-stream.ps1).
// POST /away?ms=<ms>: the app's PC has no network for so long; the server and the Host go on, and nobody is told.
import { createHash, randomBytes, randomUUID } from 'node:crypto';
import { createSocket } from 'node:dgram';
import { createServer } from 'node:http';
import { once } from 'node:events';
import { mkdtempSync } from 'node:fs';
import { networkInterfaces, tmpdir } from 'node:os';
import { join } from 'node:path';
import { Vault } from '../../server/src/vault.mjs';
import { Store } from '../../server/src/store.mjs';
import { buildServer, VERSION } from '../../server/src/http.mjs';
import { addPcDesktop, addVmDesktop, joinDesktop } from '../../server/src/desktop-kind.mjs';
import { hashPassword, newToken, tokenHash } from '../../server/src/security.mjs';
import { saveCarried, takeCarried } from '../../server/src/session-carry.mjs';
import { Line, seeded } from './line.mjs';
import { SecondDesktop } from './second-desktop.mjs';

const [publicOrigin, machineUuid, controlPort = '8181', withLine] = process.argv.slice(2);
const say = (...a) => console.log(new Date().toISOString().slice(11, 23), ...a);
// Every input goes through this thread: when it stood for more than 0.1 s, and how long (a wheel that came late twice, 52707339871 and 53277341249).
{ let turn = performance.now(); setInterval(() => { const now = performance.now(), late = now - turn - 20; turn = now; if (late > 100) say('broker stood', Math.round(late), 'ms'); }, 20).unref(); }
setTimeout(() => { say('time is up'); process.exit(3); }, 7 * 60 * 60_000).unref();

const localPc = process.env.PROBE_PC === '1'; let desk = 'pve-60000';
const vm = { vmid: 60000, node: 'synthetic', name: 'Probe desktop', status: 'running', machineUuid: localPc ? randomUUID() : machineUuid.toLowerCase() }, vms = [vm];
const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
const admin = store.addUser({ name: 'chief', role: 'admin', passwordHash: await hashPassword('Probe-admin-1280') });
store.addUser({ name: 'probe', passwordHash: await hashPassword('Probe-desk-1280') });
store.syncProxmox([vm], admin);
store.saveSetting('proxmox', vault.seal({ endpoint: 'https://synthetic.invalid', tokenId: 'probe@pve!qa', secret: 'not-a-secret' }), admin);
if (!localPc) store.assign('probe', 'pve-60000');
const devices = (process.env.PROBE_DEVICES ?? '').split(',');
if (!localPc) store.updateAssignmentPolicy('probe', 'pve-60000', { ...(devices.includes('drops') || devices.includes('drags') ? { clipboardPolicy: { textToRemote: true, textToLocal: true, filesToRemote: true, filesToLocal: true } } : {}), devicePolicy: { drives: devices.includes('folders') || devices.includes('drags'), printers: devices.includes('printing') || devices.includes('defaults'), usbDevices: false, smartCards: false, serialPorts: false } });
// The app refuses the desktop of the PC it runs on (same-pc-v1), as it should. Here both are one machine on purpose (run.ps1 -App).
const listDesktops = store.listDesktops.bind(store);
store.listDesktops = id => listDesktops(id).map(({ hostMachineTag, ...row }) => row);
const proxmox = { inventory: async () => vms, machineIdentity: async (config, vmid) => ({ machineUuid: (vms.find(v => v.vmid === vmid) ?? vm).machineUuid, pveOsType: 'win11', osFamily: 'windows', osSource: 'proxmox-config' }) };
if (process.env.PROBE_CONSOLE === '1') { const one = async (config, vmid) => ({ node: vm.node, vmid, machineUuid: vm.machineUuid, model: 'std' }); Object.assign(proxmox, { consoleIdentity: one, consoleSnapshot: one }); }
// How each stream was started: was Windows locked, is its lock screen to be shown, was Proxmox's display named, how many monitors.
const starts = [];
const port = Number(new URL(publicOrigin).port || 80), line = withLine === 'line' ? new Line(seeded(1)) : null, inner = line ? port + 10 : port;
const directory = mkdtempSync(join(tmpdir(), 'multitap-probe-')), ends = []; let server;
async function start() {
const next = await buildServer({ store, vault, proxmox, publicOrigin, allowInsecureHttp: true, downloadDir: process.env.PROBE_DOWNLOADS || undefined, pcPowerOptions: { wakeBlocked: () => 'NO_LAN_SENDER' },
  relayOptions: { carried: takeCarried(directory), udp: { host: '127.0.0.1', port: port + 2, media: true, logger: console,
    relays: { host: [{ host: '127.0.0.1', port: port + 2 }], client: [{ host: process.env.PROBE_CLIENT_RELAY || '127.0.0.1', port: line ? port + 3 : port + 2 }] } } },
  logger: { error: (...a) => say('broker error', ...a) } });
const send = next.relay.send.bind(next.relay); next.relay.send = (ws, value, ...rest) => { if (value?.type === 'session.start') { const row = { at: new Date().toISOString(), locked: next.relay.hosts.get(desk)?.capabilities?.windowsLocked === true, marker: value.lockStreamProtocol ?? null, console: value.hasConsole === true, proof: !!value.consoleProfile, monitors: value.mediaProtocol === 'tracks-v1' ? value.tracks?.length ?? 2 : 1 }; starts.push(row); say('a start', JSON.stringify(row)); } return send(ws, value, ...rest); };
next.prependListener('request', q => say('http', q.method, q.url.split('?')[0]));
next.prependListener('upgrade', q => say('upgrade', q.url.split('?')[0].replace(/[0-9a-f-]{36}/, ':id')));
next.listen(inner, '127.0.0.1'); await once(next, 'listening'); server = next;
// Why each stream ended, or waits for its viewer, in the server's own words, with what was still to be sent to the viewer: a viewer whose line is cut off is told nothing (close code 1006).
for (const [owner, name, what] of [[next.relay, 'stop', 'ends'], [next.relay.resume, 'detachClient', 'waits']]) { const work = owner[name].bind(owner); owner[name] = (session, ...rest) => { const row = { at: new Date().toISOString(), what, reason: rest[0] ?? 'disconnected', ...(typeof rest[1] === 'string' ? { detail: rest[1] } : {}), unsent: session.ws?.bufferedAmount ?? null, answered: session.alive }; ends.push(row); say('a stream', JSON.stringify(row)); return work(session, ...rest); }; }
}
await start();
let door = null;
const open = async () => { door = line.tcp(port, inner, first => /^[A-Z]+ \/api\/v1\/(hosts|admin)\//.test(first)); await once(door, 'listening'); };
async function restart(away, closed) {
  if (closed) door?.close();
  const old = server, began = performance.now(), since = () => Math.round(performance.now() - began); server = null; say('the server stops');
  const streams = old.relay.carry(value => saveCarried(directory, value)); await new Promise(done => old.close(done)); const stoppedMs = since();
  await new Promise(done => setTimeout(done, away)); await start(); if (closed && line) await open(); say('the next server runs'); return { streams, taken: server.relay.carriedSessions, stoppedMs, awayMs: since() };
}
if (line) { line.udp(port + 3, port + 2); await open(); }
say('broker', VERSION, 'ready on', publicOrigin);

const call = async (path, options = {}) => {
  const answer = await fetch(publicOrigin + path, { ...options, headers: { Origin: publicOrigin, ...(options.body ? { 'Content-Type': 'application/json' } : {}), ...options.headers } });
  return { status: answer.status, body: await answer.json().catch(() => null), cookie: answer.headers.getSetCookie?.().map(c => c.split(';')[0]).join('; ') };
};
const signIn = async () => { const login = await call('/api/v1/admin/login', { method: 'POST', body: JSON.stringify({ username: 'chief', password: 'Probe-admin-1280' }) }); return { login, headers: { Cookie: login.cookie, 'X-CSRF-Token': login.body?.csrfToken } }; };
// As an administrator does it: sign in, look at the waiting request, tick that the code is the same, approve.
async function approve() {
  const { login, headers } = await signIn();
  if (login.status !== 200) return { step: 'login', ...login, cookie: undefined };
  const listing = await call('/api/v1/admin/hosts/requests', { headers });
  const [waiting] = listing.body?.requests ?? [];
  if (!waiting) return { step: 'list', status: listing.status, body: listing.body };
  if (localPc) {
    const pc = await call(`/api/v1/admin/hosts/requests/${waiting.requestId}/approve-pc`, { method: 'POST', headers, body: JSON.stringify({ name: 'Probe PC', acknowledgeCode: true, acknowledgeUnlinked: true }) });
    if (pc.status === 200) { desk = store.db.prepare('SELECT desktop_id FROM local_pc_approvals').get().desktop_id; store.assign('probe', desk); }
    return { step: 'approve', status: pc.status, body: pc.body, code: waiting.verificationCode, hostname: waiting.hostname, version: waiting.version, matchState: waiting.matchState, desk };
  }
  const approved = await call(`/api/v1/admin/hosts/requests/${waiting.requestId}/approve`, { method: 'POST', headers, body: JSON.stringify({ desktopId: waiting.suggestedDesktopId, acknowledgeCode: true }) });
  return { step: 'approve', status: approved.status, body: approved.body, code: waiting.verificationCode, hostname: waiting.hostname, version: waiting.version, matchState: waiting.matchState };
}
// desktop-now-v1: the desktop goes on as the other kind, a VM as a local PC or the other way round, as the administrator console makes it; its Host comes in anew.
function otherKind() {
  const from = desk, pc = store.db.prepare('SELECT kind FROM desktops WHERE id=?').get(from).kind === 'pc', now = Date.now();
  desk = store.transaction(() => {
    const to = pc ? addVmDesktop(store, { name: 'x', vmid: localPc ? 60001 : 60000, node: vm.node, now }) : addPcDesktop(store, 'pc-' + randomUUID(), 'x', now);
    joinDesktop({ store, vault }, from, to, { take: true, actor: admin, now }); return to;
  });
  server.relay.revalidate(); say('the desktop', from, 'goes on as', desk); return { from, id: desk };
}
// Every state of a Host update with the time since it was asked for, and whether the desktop was being watched then.
const update = { since: 0, steps: [] };
setInterval(() => {
  const operation = server?.relay.hostUpdate.operations.get('pve-60000'), connected = !!server?.relay.hosts.get('pve-60000'), sessions = server?.relay.sessions.size ?? 0;
  // When the desktop was last watched: what the server asks for by itself must come its idle time after that.
  if (sessions) update.watchedMs = Math.round(performance.now() - update.since);
  if (!operation) return;
  const key = [operation.status, operation.code, connected, sessions].join(); if (update.key === key) return;
  update.key = key; const row = { ms: Math.round(performance.now() - update.since), status: operation.status, code: operation.code, source: operation.source ?? null, host: connected, sessions }; update.steps.push(row); say('host update', JSON.stringify(row));
}, 10).unref();
async function updateHosts(version, via) {
  if (via === 'app') {
    const app = async (path, token, body) => { const answer = await fetch(publicOrigin + path, { method: body ? 'POST' : 'GET', body: body && JSON.stringify(body), headers: { ...(body ? { 'Content-Type': 'application/json' } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}) } }); return { status: answer.status, body: await answer.json().catch(() => null) }; };
    const login = await app('/api/v1/auth/login', null, { username: 'chief', password: 'Probe-admin-1280' }); if (login.status !== 200) return { step: 'login', status: login.status, body: login.body };
    const token = login.body.sessionToken, list = await app('/api/v1/desktops', token); if (list.status !== 200) return { step: 'list', status: list.status, body: list.body };
    // The app takes this way only when the list says the server knows it.
    const named = list.body.desktops.find(d => d.id === 'pve-60000')?.hostUpdate?.batchProtocol ?? null; if (named !== 'host-update-batch-v1') return { step: 'list', status: list.status, named };
    update.since = performance.now(); const asked = await app('/api/v1/host-updates', token, { version, disconnectSessions: true, desktopIds: ['pve-60000'] }); return { status: asked.status, body: asked.body, via, named };
  }
  const { login, headers } = await signIn(); if (login.status !== 200) return { step: 'login', status: login.status, body: login.body };
  // The switch of the administrator console's 업데이트 page; the server answers with where it stands.
  if (via === 'auto') { update.since = performance.now(); const turned = await call('/api/v1/admin/host-updates/auto', { method: 'PUT', headers, body: JSON.stringify({ enabled: true }) }); return { status: turned.status, body: turned.body, via }; }
  update.since = performance.now(); const asked = await call('/api/v1/admin/host-updates/all', { method: 'POST', headers, body: JSON.stringify({ version }) }); return { status: asked.status, body: asked.body };
}
const sleeper = { id: 'pc-5a5a5a5a-0000-4000-8000-000000000001', uuid: '5a5a5a5a-0000-4000-8000-000000000001', mac: '02:00:00:00:00:01' };
async function wake() {
  const host = server.relay.hosts.get('pve-60000'), keys = [...(host?.wakeRelay ?? [])];
  // Nothing to ask yet: the Host tells its networks with its hello, and again when Windows learns the gateway.
  if (!keys.length) return { step: 'networks', told: !!host?.wakeRelay };
  const now = Date.now(), hostId = randomUUID();
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc','made up','Windows',1,?)").run(sleeper.id, 'Sleeper', now);
  store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(hostId, sleeper.id, tokenHash(newToken()), 'SLEEPER', sleeper.uuid, host.version ?? '', now);
  store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(sleeper.id, hostId, sleeper.uuid, now, 'chief');
  store.db.prepare('INSERT INTO pc_wake(desktop_id,host_id,adapters,reported_at,networks) VALUES(?,?,?,?,?)').run(sleeper.id, hostId, JSON.stringify([{ mac: sleeper.mac, wakeEnabled: true, magicPacket: true }]), now, JSON.stringify(keys));
  const packet = Buffer.concat([Buffer.alloc(6, 0xff), ...Array.from({ length: 16 }, () => Buffer.from(sleeper.mac.split(':').map(byte => parseInt(byte, 16))))]);
  let heard = 0; const listeners = [];
  for (const list of Object.values(networkInterfaces())) for (const entry of list ?? []) {
    if (entry.family !== 'IPv4' || entry.internal) continue;
    const socket = createSocket({ type: 'udp4', reuseAddr: true }); socket.on('message', message => { if (message.equals(packet)) heard++; });
    if (await new Promise(done => { socket.once('error', () => done(false)); socket.bind(9, entry.address, () => done(true)); })) listeners.push(socket); else socket.close();
  }
  try {
    const app = async (path, token, body) => { const answer = await fetch(publicOrigin + path, { method: body ? 'POST' : 'GET', body: body && JSON.stringify(body), headers: { ...(body ? { 'Content-Type': 'application/json' } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}) } }); return { status: answer.status, body: await answer.json().catch(() => null) }; };
    const login = await app('/api/v1/auth/login', null, { username: 'chief', password: 'Probe-admin-1280' }); if (login.status !== 200) return { step: 'login', status: login.status, body: login.body };
    const token = login.body.sessionToken, list = await app('/api/v1/desktops', token), listed = list.body?.desktops?.find(d => d.id === sleeper.id)?.pcPower ?? null;
    const asked = await app(`/api/v1/desktops/${sleeper.id}/power`, token, { action: 'start' }); let task = asked.body?.powerTask ?? null;
    for (let i = 0; i < 80 && task?.status === 'submitted'; i++) { await new Promise(done => setTimeout(done, 100)); task = (await app(`/api/v1/desktops/${sleeper.id}/power/tasks/${task.id}`, token)).body?.powerTask ?? task; }
    // The packets come back to a listener here, if at all, within the moment they leave.
    await new Promise(done => setTimeout(done, 500));
    const audit = store.db.prepare("SELECT event,subject FROM audit_events WHERE subject LIKE ? ORDER BY created_at").all(sleeper.id + '%').map(row => row.event + ':' + row.subject);
    return { step: 'wake', networks: keys.length, listed, asked: asked.status, status: task?.status ?? null, exitStatus: task?.exitStatus ?? null, audit, listeners: listeners.length, heard };
  } finally {
    for (const socket of listeners) socket.close();
    // The made-up PC goes again: the steps after this one see the server as before.
    server.relay.pcPower.operations.delete(sleeper.id); store.db.prepare('DELETE FROM desktops WHERE id=?').run(sleeper.id);
  }
}
// POST /awake?on=1|0 (host-awake-v1): what an app's keep-awake switch asks of a PC's Host, asked of this run's Host.
// The app's own route is for approved PCs and this Host is a VM's, so the question goes straight to it; the hello
// that says the Host can do it, the question and the answer are the real ones. GET /awake: what the Host last told.
async function awake(on) {
  const told = () => server.relay.hosts.get('pve-60000')?.awake ?? null;
  if (on === null) return { step: 'told', told: told(), connected: server.relay.hostConnected('pve-60000') };
  if (typeof told() !== 'boolean') return { step: 'hello', told: told() };
  const answer = await server.relay.pcPower.askAwake('pve-60000', on);
  return { step: 'awake', asked: on, answer, told: told() };
}
// POST /monitors?n=2: what the app's own count change does, asked by the administrator at a desktop nobody uses. The next connection
// for one picture has to change it back first. by=1, 2, ...: another administrator (one of them may ask ten times a minute).
const chiefs = {};
async function monitors(count, by = 0) {
  const name = `chief${by || ''}`, chief = chiefs[name];
  if (by && chief === undefined) { store.addUser({ name, role: 'admin', passwordHash: await hashPassword('Probe-admin-1280') }); chiefs[name] = null; }
  const app = async (path, body) => { const answer = await fetch(publicOrigin + path, { method: body ? 'POST' : 'GET', body: body && JSON.stringify(body), headers: { ...(body ? { 'Content-Type': 'application/json' } : {}), ...(chiefs[name] ? { Authorization: `Bearer ${chiefs[name]}` } : {}) } }); return { status: answer.status, body: await answer.json().catch(() => null) }; };
  if (!chief) { let login = await app('/api/v1/auth/login', { username: name, password: 'Probe-admin-1280' });
    // An earlier step signed this administrator in: that sign-in ends here.
    if (login.body?.error?.code === 'login_confirmation_required') login = await app('/api/v1/auth/login/confirm', { challengeToken: login.body.error.details.challengeToken, confirm: true });
    if (login.status !== 200) return { step: 'login', ...login }; chiefs[name] = login.body.sessionToken; }
  const asked = await app('/api/v1/desktops/pve-60000/display', { count }); if (asked.status === 401) chiefs[name] = null; if (asked.status >= 300) return { ok: false, ...asked };
  const operation = asked.body?.display?.operation?.id;
  for (let i = 0; i < 150; i++) {
    const d = (await app('/api/v1/desktops')).body?.desktops?.find(one => one.id === 'pve-60000'), ids = d?.host?.capabilities?.monitors?.length;
    if (d?.display?.activeCount === count && !d.display.stale && !d.display.busy && ids === count) return { ok: true, afterMs: i * 100 };
    // The Host's own answer, when it is a refusal.
    const said = operation && (await app(`/api/v1/desktops/pve-60000/display/operations/${operation}`)).body?.display?.operation; if (said?.status === 'failed') return { ok: false, asked: asked.status, status: said.status, error: said.error, afterMs: i * 100 };
    await new Promise(done => setTimeout(done, 100));
  }
  return { ok: false, asked: asked.status };
}
let second = null;
function addSecond() {
  if (second) return; const row = { vmid: 60001, node: 'synthetic', name: 'Second desktop', status: 'running', machineUuid: randomUUID() }, token = newToken(), enrollment = tokenHash(newToken());
  vms.push(row); store.syncProxmox(vms, admin); store.assign('probe', 'pve-60001');
  store.updateAssignmentPolicy('probe', 'pve-60001', { clipboardPolicy: { textToRemote: false, textToLocal: false, filesToRemote: true, filesToLocal: true } }, admin);
  store.issueEnrollment('pve-60001', row.machineUuid, enrollment, admin); store.consumeEnrollment(enrollment, row.machineUuid, { hostname: 'SECOND', version: VERSION, tokenHash: tokenHash(token) });
  second = new SecondDesktop({ port: inner, token, machineUuid: row.machineUuid, say });
  second.files = [{ path: 'From second/report.bin', bytes: randomBytes(3 << 20) }, { path: 'From second/2026/empty.txt', bytes: Buffer.alloc(0) }, { path: 'note.txt', bytes: Buffer.from('from the second desktop') }];
}
const secondSays = () => second && { connected: server?.relay.hostConnected('pve-60001') === true, inputs: second.inputs, drops: second.drops, ends: second.ends, size: [second.width, second.height],
  files: second.files.map(f => ({ path: f.path, size: f.bytes.length, sha256: createHash('sha256').update(f.bytes).digest('hex') })) };
const state = () => {
  if (!server) return { version: VERSION, host: { connected: false }, sessions: [], events: [], hostRows: [] };
  const host = server.relay.hosts.get(desk);
  return { version: VERSION, host: host ? { connected: true, version: host.version, capabilities: host.capabilities } : { connected: false },
    sessions: [...server.relay.sessions.values()].map(s => ({ id: s.id, attached: !!s.ws, ready: s.streamReady === true })), ends: ends.slice(-6), starts,
    events: store.db.prepare('SELECT event,subject,created_at FROM audit_events ORDER BY created_at').all(),
    hostRows: store.db.prepare("SELECT row FROM records.host_diagnostic_events ORDER BY received_at").all().map(r => JSON.parse(r.row)) };
};
const events = () => store.db.prepare('SELECT report FROM records.client_diagnostics ORDER BY received_at').all().flatMap(r => { try { return JSON.parse(r.report).events ?? []; } catch { return []; } });
let hostWord; setInterval(() => { const c = server?.relay.hosts.get(desk)?.capabilities, word = c ? JSON.stringify({ display: c.virtualDisplayReady, monitors: c.monitors?.length, reason: c.viewportFailureReason ?? '' }) : 'away'; if (word !== hostWord) say('host', hostWord = word); }, 250).unref();
createServer(async (q, r) => {
  const answer = (status, value) => { r.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8' }); r.end(JSON.stringify(value)); };
  try {
    if (q.method === 'GET' && q.url === '/state') return answer(200, state());
    if (q.method === 'GET' && q.url === '/events') return answer(200, events());
    if (q.method === 'POST' && q.url === '/approve') return answer(200, await approve());
    if (q.method === 'POST' && q.url === '/kind') return answer(200, otherKind());
    if (q.method === 'POST' && q.url === '/second') { addSecond(); return answer(200, secondSays()); }
    if (q.method === 'POST' && q.url.startsWith('/monitors')) { const asks = new URL(q.url, publicOrigin).searchParams; return answer(200, await monitors(Number(asks.get('n')), Number(asks.get('by') ?? 0))); }
    if (q.method === 'GET' && q.url === '/second') return answer(200, secondSays());
    if (q.method === 'POST' && q.url === '/wake') return answer(200, await wake());
    if (q.method === 'POST' && (q.url === '/awake?on=1' || q.url === '/awake?on=0')) return answer(200, await awake(q.url.endsWith('1')));
    if (q.method === 'GET' && q.url === '/awake') return answer(200, await awake(null));
    if (q.method === 'POST' && q.url.startsWith('/update')) return answer(200, await updateHosts(new URL(q.url, publicOrigin).searchParams.get('version'), new URL(q.url, publicOrigin).searchParams.get('via')));
    if (q.method === 'GET' && q.url === '/update') return answer(200, { ...update, auto: server?.relay.hostAutoUpdate?.view() ?? null });
    if (q.method === 'POST' && q.url === '/cut') { let n = 0; for (const s of server.relay.sessions.values()) if (s.ws) { s.ws._socket?.destroy(); n++; } return answer(200, { cut: n }); }
    if (q.method === 'POST' && q.url === '/cut-host') { const h = server.relay.hosts.get(desk); h?.ws?._socket?.destroy(); return answer(200, { cut: h ? 1 : 0 }); }
    // Two monitors: the Host's own socket for their pictures.
    if (q.method === 'POST' && q.url === '/cut-tracks') { let n = 0; for (const s of server.relay.sessions.values()) if (s.trackTunnel) { s.trackTunnel._socket?.destroy(); n++; } return answer(200, { cut: n }); }
    if (q.method === 'POST' && q.url.startsWith('/restart')) { const asks = new URL(q.url, publicOrigin).searchParams; return answer(200, await restart(Number(asks.get('away') ?? 3000), asks.get('closed') === '1')); }
    if (line && q.method === 'POST' && q.url.startsWith('/line/')) { line.use(q.url.slice(6)); return answer(200, line.state()); }
    if (line && q.method === 'GET' && q.url === '/line') return answer(200, line.state());
    if (line && q.method === 'POST' && q.url.startsWith('/away')) { const ms = Number(new URL(q.url, publicOrigin).searchParams.get('ms') ?? 180000); say('the network of the app is away for', ms); line.away(ms); return answer(200, { ms }); }
    answer(404, {});
  } catch (error) { say('control', error); answer(500, { error: String(error?.message ?? error) }); }
}).listen(Number(controlPort), '127.0.0.1');
