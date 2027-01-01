// "Proxmox에서 찾기" and what belongs to it over the real HTTP server, a real relay with a Host channel and a person's
// session, and real HTTPS fakes of two Proxmox servers (docs/design-multi-proxmox.md: C1, C3, C5, V4).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { setTimeout as delay } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { VmTwins } from '../src/vm-twins.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { connectAll, QuickProxmox, severalProxmox } from './helpers/several-proxmox.mjs';
import { localPc, people, somePc } from './helpers/machines.mjs';

const origin = 'https://vm-link.fixture.invalid';
async function fixture(t, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), sockets = [], fakes = await severalProxmox(t, 2, { vmids: [100, 101] }), errors = [];
  const admin = store.addUser({ name: 'link-admin', role: 'admin', passwordHash: 'fake-no-login' }), user = store.addUser({ name: 'link-user', role: 'user', passwordHash: 'fake-no-login' });
  const ids = connectAll(store, vault, fakes, admin); store.keepSetting('proxmox_initialized', '1'); fakes[1].vms.set(300, { ...fakes[1].vms.get(100), uuid: somePc, name: 'ACCOUNTING' });
  const adminToken = newToken(), clientToken = newToken(), now = Date.now();
  store.createSession(store.findUser('link-admin'), tokenHash(adminToken), now, 3600000, 'admin'); store.createSession(store.findUser('link-user'), tokenHash(clientToken), now, 3600000, 'client');
  const server = await buildServer({ store, vault, proxmox: new QuickProxmox(), publicOrigin: origin, relayOptions: { authorizationMs: 60000, heartbeatMs: 60000 }, logger: { error: value => errors.push(value) }, ...options });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); const base = 'http://127.0.0.1:' + server.address().port;
  t.after(async () => { for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); assert.deepEqual(errors, []); });
  const call = async (path, data, { method = data ? 'POST' : 'GET', client = false, csrf = vault.csrf(adminToken) } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Origin: origin, ...(data ? { 'Content-Type': 'application/json' } : {}), ...(client ? { Authorization: 'Bearer ' + clientToken } : { Cookie: '__Secure-multitap-admin=' + adminToken, 'X-CSRF-Token': csrf }) }, body: data && JSON.stringify(data) });
    return { status: response.status, body: await response.json() };
  };
  const open = async (path, headers) => { const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1' + path, { headers, perMessageDeflate: false }), messages = []; sockets.push(ws); ws.on('error', () => {}); ws.on('message', (data, binary) => { if (!binary) messages.push(JSON.parse(data)); });
    const refused = new Promise(resolve => ws.once('unexpected-response', (_req, response) => { response.resume(); resolve(response.statusCode); })); const status = await Promise.race([once(ws, 'open').then(() => 101), refused]); return Object.assign(ws, { messages, status }); };
  const channel = (token, machine) => open('/hosts/channel', { Authorization: 'Host ' + token, 'X-Multitap-Host-Protocol': 'capabilities-v1', ...(machine ? { 'X-Multitap-Host-Machine': machine } : {}) });
  return { store, vault, server, relay: server.relay, admin, user, fakes, ids, call, open, channel, clientToken };
}
const until = async (what, ms = 5000) => { for (const end = performance.now() + ms; !what();) { assert.ok(performance.now() < end, 'it did not happen in time'); await delay(10); } };

test('a local PC becomes its VM: somebody is there, is named, and is cut only when the administrator says so; the Host comes back by itself with its token', async t => {
  const f = await fixture(t), pc = localPc(f, { fetched: true }), { relay } = f, host = await f.channel(pc.token, somePc); assert.equal(host.status, 101); await until(() => relay.hostConnected(pc.id));
  const before = (await f.call('/desktops', undefined, { client: true })).body.desktops.find(row => row.id === pc.id); assert.equal(Object.hasOwn(before, 'formerId'), false);
  const found = await f.call('/admin/desktops/vm-candidates'); assert.equal(found.status, 200, JSON.stringify(found.body));
  assert.deepEqual(found.body.candidates, [{ desktopId: pc.id, name: '회계 PC', kind: 'pc', online: true, places: [{ connection: 2, connectionName: '지점', vmid: 300, node: 'pve', vmName: 'ACCOUNTING', status: 'running', consoleReady: true, copy: false, takenBy: null }], ready: true }]);
  assert.deepEqual([found.body.unread, typeof found.body.checkedAt], [[], 'string']);
  const link = more => f.call(`/admin/desktops/${pc.id}/link-vm`, { connection: 2, node: 'pve', vmid: 300, ...more });
  // Somebody is connected.
  const ended = []; relay.sessions.set('s1', { id: 's1', desktopId: pc.id, userId: f.user, mode: 'stream', ws: null });
  const busy = await link(); assert.deepEqual([busy.status, busy.body.error.code, busy.body.error.details], [409, 'desktop_in_use', { account: 'link-user' }]); assert.ok(relay.sessions.has('s1')); assert.equal(f.store.desktopName(pc.id), '회계 PC');
  // Hers ends with the word every released app has for it; only after everything else was fine.
  const stop = relay.stop.bind(relay), ws = { readyState: 3, close() {} }; relay.sessions.get('s1').ws = ws; relay.stop = (session, reason) => { ended.push(reason); relay.sessions.delete(session.id); };
  const wrong = await f.call(`/admin/desktops/${pc.id}/link-vm`, { connection: 1, node: 'pve', vmid: 100, endSessions: true }); assert.deepEqual([wrong.status, wrong.body.error.code, ended], [409, 'vm_already_registered', []]);
  const closed = once(host, 'close', { signal: AbortSignal.timeout(5000) }), linked = await link({ endSessions: true }); relay.stop = stop; assert.deepEqual([linked.status, linked.body], [200, { desktopId: 'pve-300', formerId: pc.id }], JSON.stringify(linked.body)); assert.deepEqual(ended, ['desktop_changed']);
  await closed; assert.equal(relay.hosts.has(pc.id), false); assert.equal((await f.channel(pc.token, somePc)).status, 101); await until(() => relay.hostConnected('pve-300'));
  const after = (await f.call('/desktops', undefined, { client: true })).body.desktops.find(row => row.id === 'pve-300'); assert.deepEqual([after.name, after.kind, after.formerId], ['회계 PC', 'vm', pc.id]); assert.equal(people(f.store, 'pve-300').length, 2);
  // Nothing about the Proxmox goes to an app.
  assert.doesNotMatch(JSON.stringify((await f.call('/desktops', undefined, { client: true })).body), /지점|본사|"connection(Name)?"|pve_conn|127\.0\.0\.1:/);
  assert.equal((await f.call('/admin/desktops/vm-candidates')).body.candidates.length, 0);
  // And back.
  const back = await f.call('/admin/desktops/pve-300/to-local-pc', { confirm: true }); assert.deepEqual([back.status, back.body.formerId], [200, 'pve-300']); assert.equal((await f.channel(pc.token, somePc)).status, 101); await until(() => relay.hostConnected(back.body.desktopId));
});

test('a Host update under way holds it, one that ended without an answer does not (C5)', async t => {
  const f = await fixture(t), pc = localPc(f, { fetched: true }), link = () => f.call(`/admin/desktops/${pc.id}/link-vm`, { connection: 2, node: 'pve', vmid: 300, endSessions: true }); await f.channel(pc.token); await until(() => f.relay.hostConnected(pc.id));
  f.relay.hostUpdate.operations.set(pc.id, { status: 'installing' }); const held = await link(); assert.deepEqual([held.status, held.body.error.code], [409, 'host_update_in_progress']);
  f.relay.hostUpdate.operations.set(pc.id, { status: 'unknown' }); assert.equal((await link()).status, 200); assert.equal(f.relay.hostUpdate.operations.has(pc.id), false);
});

test('only an administrator, with the token of the page, and only these questions', async t => {
  const f = await fixture(t), pc = localPc(f), path = `/admin/desktops/${pc.id}/link-vm`, data = { connection: 2, node: 'pve', vmid: 300 };
  assert.equal((await f.call(path, data, { csrf: 'x' })).status, 403); assert.equal((await f.call(path, data, { client: true })).status, 401); assert.equal((await f.call(path)).status, 405); assert.equal((await f.call('/admin/desktops/vm-candidates', { a: 1 })).status, 405);
  for (const query of ['?id=', '?id=a%20b', '?other=1', `?id=${pc.id}&id=${pc.id}`]) assert.equal((await f.call('/admin/desktops/vm-candidates' + query)).status, 400, query); const none = await f.call('/admin/desktops/vm-candidates?id=pc-none'); assert.deepEqual([none.status, none.body.error.code], [404, 'desktop_not_found']);
  const one = await f.call('/admin/desktops/vm-candidates?id=' + f.ids(1, 100)); assert.deepEqual(one.body.candidates.map(row => [row.kind, row.places.map(place => [place.connection, place.current]), row.ready]), [['vm', [[1, true]], false]]);
  assert.equal(f.store.desktopName(pc.id), '회계 PC');
});

test('V4: a second Host of one registration, while the first answers, is recorded once; one that only dials again is not', async t => {
  const f = await fixture(t), pc = localPc(f, { fetched: true }), events = () => f.store.db.prepare("SELECT event,subject FROM audit_events WHERE event GLOB 'desktop_*host*' ORDER BY id").all().map(row => `${row.event} ${row.subject}`); let now = 1_000_000;
  f.relay.vmTwins.now = () => now; const host = await f.channel(pc.token, somePc); assert.equal(host.status, 101);
  assert.equal((await f.channel(pc.token, somePc)).status, 409); now += 30000; assert.equal((await f.channel(pc.token, somePc)).status, 409); assert.deepEqual(events(), []);
  now += 31000; assert.equal((await f.channel(pc.token, somePc)).status, 409); now += 1000; assert.equal((await f.channel(pc.token, somePc)).status, 409); assert.deepEqual(events(), [`desktop_second_host ${pc.id}`]); assert.equal(host.readyState, WebSocket.OPEN);
});

test('V4: a Host that is connected while its VM stays off is recorded once a day; a VM that is being started or stopped is not', () => {
  const told = [], online = new Set(['pve-1']); let now = 1_000_000; const twins = new VmTwins({ store: { audit: (event, actor, subject) => told.push([event, actor, subject]) }, hostOnline: id => online.has(id), now: () => now });
  const target = { desktopId: 'pve-1', conn: 2, node: 'pve', vmid: 100 }, seen = (status, more = {}) => twins.seen({ ...target, ...more }, { node: 'pve', vmid: 100, status }); const wait = ms => { now += ms; };
  seen('stopped'); wait(10000); seen('stopped'); wait(40000); seen('running'); wait(40000); seen('stopped'); wait(59000); seen('stopped'); assert.deepEqual(told, []);
  online.clear(); seen('stopped'); online.add('pve-1'); wait(5000); seen('stopped'); wait(30000); seen('stopped', { conn: 1 }); wait(40000); assert.deepEqual(told, []);
  twins.seen(target, { node: 'pve', vmid: 100, status: 'unknown', powerError: 'proxmox_unreachable' }); seen('stopped'); wait(60000); seen('stopped'); wait(1000); seen('stopped'); assert.deepEqual(told, [['desktop_host_on_vm_off', 'server', 'pve-1']]);
  wait(86400000); seen('stopped'); assert.equal(told.length, 2);
});

test('C3: a real session: she is told, the Host puts its displays back first, and only then is it the VM', async t => {
  const f = await fixture(t), pc = localPc(f, { fetched: true }), { relay } = f, host = await f.channel(pc.token, somePc), link = more => f.call(`/admin/desktops/${pc.id}/link-vm`, { connection: 2, node: 'pve', vmid: 300, ...more });
  const say = value => host.send(JSON.stringify(value)), heard = (ws, type) => ws.messages.find(value => value.type === type);
  say({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true, sessionStopProtocol: 'stop-v1', monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] } });
  await until(() => heard(host, 'host.capabilities.ack')); assert.equal(heard(host, 'host.capabilities.ack').accepted, true);
  // She pressed connect and has not arrived yet: that counts as well.
  const ticket = await f.call(`/desktops/${pc.id}/connect`, { mode: 'stream' }, { client: true }); assert.equal(ticket.status, 200, JSON.stringify(ticket.body));
  const early = await link(); assert.deepEqual([early.body.error.code, early.body.error.details], ['desktop_in_use', { account: 'link-user' }]);
  const client = await f.open('/sessions/' + ticket.body.sessionId, { Authorization: 'Bearer ' + f.clientToken }); assert.equal(client.status, 101); await until(() => heard(host, 'session.start'));
  const busy = await link(); assert.deepEqual([busy.status, busy.body.error.code, busy.body.error.details], [409, 'desktop_in_use', { account: 'link-user' }]); assert.equal(client.readyState, WebSocket.OPEN);
  let done = false; const linking = link({ endSessions: true }).then(answer => { done = true; return answer; });
  await until(() => heard(client, 'session.ended') && heard(host, 'session.stop')); assert.equal(heard(client, 'session.ended').reason, 'desktop_changed'); await delay(300);
  assert.deepEqual([done, host.readyState, f.store.desktopName(pc.id)], [false, WebSocket.OPEN, '회계 PC'], 'its displays are not back yet');
  const stop = heard(host, 'session.stop'); say({ type: 'host.session.stopped', sessionId: stop.sessionId, sessionStopProtocol: 'stop-v1', stopRequestId: stop.stopRequestId, workerQuiescent: true, profileRequired: true, profileRestored: true });
  say({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true, sessionStopProtocol: 'stop-v1', monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] } });
  const linked = await linking; assert.deepEqual([linked.status, linked.body], [200, { desktopId: 'pve-300', formerId: pc.id }], JSON.stringify(linked.body)); await until(() => host.readyState === WebSocket.CLOSED);
  assert.deepEqual(f.store.db.prepare("SELECT subject FROM audit_events WHERE event='desktop_sessions_ended'").all().map(row => row.subject), [pc.id]); assert.equal([...relay.sessions.values()].length, 0);
});

test('V2: a VM that is off while its Host is connected for a minute runs somewhere else: the page is told, and nobody turns the double on', async t => {
  const f = await fixture(t), pc = localPc(f, { fetched: true }); let now = Date.now(); f.relay.vmTwins.now = () => now;
  assert.equal((await f.call(`/admin/desktops/${pc.id}/link-vm`, { connection: 2, node: 'pve', vmid: 300 })).status, 200);
  const host = await f.channel(pc.token, somePc); assert.equal(host.status, 101); await until(() => f.relay.hostConnected('pve-300'));
  const row = async () => (await f.call('/admin/inventory')).body.desktops.find(value => value.id === 'pve-300'), read = async () => { await delay(2100); assert.equal((await f.call('/desktops/pve-300/power', undefined, { client: true })).status, 200); };
  const start = client => f.call(client ? '/desktops/pve-300/power' : '/admin/desktops/pve-300/power', { action: 'start' }, { client }), vm = f.fakes[1].vms.get(300);
  await read(); assert.equal(Object.hasOwn(await row(), 'runsElsewhere'), false); vm.status = 'stopped';
  // The page waits a minute: after a shutdown the channel of a Host can still be there for a moment.
  await read(); assert.equal(Object.hasOwn(await row(), 'runsElsewhere'), false);
  // The start does not: the Host is asked, and one that is off cannot answer.
  assert.deepEqual((({ status, body }) => [status, body.error?.code])(await start(true)), [409, 'desktop_runs_elsewhere']);
  now += 61000; await read(); assert.equal((await row()).runsElsewhere, true);
  for (const client of [false, true]) { const refused = await start(client); assert.deepEqual([refused.status, refused.body.error.code], [409, 'desktop_runs_elsewhere']); }
  assert.equal(vm.status, 'stopped'); assert.equal(f.store.db.prepare('SELECT COUNT(*) AS n FROM power_tasks').get().n, 0);
  // The other one is off again: this is the only one, and it may be turned on.
  // Its channel is still there, but nobody answers on it.
  const held = f.relay.hosts.get('pve-300'); host.pause(); assert.equal(f.relay.hostConnected('pve-300'), true); assert.equal(held.ws.readyState, WebSocket.OPEN);
  const started = await start(true); assert.ok(started.status < 300, JSON.stringify(started.body)); await until(() => vm.status === 'running');
});
test('V2: two readings far apart say nothing about the time between them', () => {
  let now = 1_000_000; const twins = new VmTwins({ store: { audit() {} }, hostOnline: () => true, now: () => now }), seen = () => twins.seen({ desktopId: 'pve-1', conn: 1, node: 'pve', vmid: 100 }, { status: 'stopped' });
  seen(); now += 121000; seen(); assert.equal(twins.elsewhere('pve-1'), false); now += 60000; seen(); assert.equal(twins.elsewhere('pve-1'), true);
  now += 121000; assert.equal(twins.elsewhere('pve-1'), false, 'not read for two minutes');
});
