// What people do with desktops while several Proxmox servers are connected, through the whole server: lists, resources, power,
// the start of a stream, Consoles, sounds, the guest agent (docs/design-multi-proxmox.md chapters 7 and 8). The fake servers have
// the same node name and the same VM IDs, and every one fails the test when the token of another reaches it.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { ProxmoxHealth } from '../src/proxmox-health.mjs';
import { VmStates } from '../src/vm-state.mjs';
import { PowerControl } from '../src/power.mjs';
import { VmAudioControl } from '../src/vm-audio.mjs';
import { saveConnection, useConnection } from '../src/proxmox-connections.mjs';
import { streamConsoleProfileProtocol } from '../src/stream-console-profile.mjs';
import { QuickProxmox, connectAll, enroll, machineUuid, severalProxmox } from './helpers/several-proxmox.mjs';

const origin = 'https://several.example';
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const timed = async work => { const from = performance.now(); const value = await work(); return { value, ms: performance.now() - from }; };
async function until(predicate, what, ms = 8000) { const end = performance.now() + ms; for (;;) { const value = await predicate(); if (value) return value; if (performance.now() > end) assert.fail('did not come: ' + what); await delay(20); } }
const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: false }], streamProfileProtocol: streamConsoleProfileProtocol };
async function socket(url, authorization) {
  const ws = new WebSocket(url, { headers: { Authorization: authorization, Origin: origin }, perMessageDeflate: false }); ws.messages = []; ws.on('error', () => {});
  ws.on('message', (data, binary) => { ws.messages.push(binary ? data : JSON.parse(data.toString())); });
  ws.take = type => until(() => { const index = ws.messages.findIndex(value => value?.type === type); return index >= 0 ? ws.messages.splice(index, 1)[0] : null; }, type, 5000);
  ws.json = value => ws.send(JSON.stringify(value)); await once(ws, 'open'); return ws;
}
async function site(t, { count = 3, vmids = [100, 101], patienceMs = 1500, ...options } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), tokens = {}, sockets = [];
  for (const [name, role] of [['alice', 'user'], ['admin', 'admin']]) { store.addUser({ name, role, passwordHash: 'fixture' }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, role === 'admin' ? 'admin' : 'client'); }
  const fakes = await severalProxmox(t, count, { vmids }), ids = connectAll(store, vault, fakes, 'fixture', { hosts: false }), hosts = new Map();
  for (const [index, fake] of fakes.entries()) for (const [vmid, vm] of fake.vms) { const id = ids(index + 1, vmid); hosts.set(id, enroll(store, id, vm.uuid).token); store.assign('alice', id); }
  const server = await buildServer({ store, vault, proxmox: new QuickProxmox({ patienceMs }), publicOrigin: origin, logger: { error: value => assert.fail(JSON.stringify(value)) },
    relayOptions: { authorizationMs: 50, heartbeatMs: 5000 }, powerOptions: { cacheMs: 100, answerMs: 600, submitMs: 2000, askMs: 300, hushMs: patienceMs + 200, settleMs: 0 }, ...options });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); const at = '127.0.0.1:' + server.address().port;
  t.after(async () => { for (const ws of sockets) ws.terminate(); server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const answer = async (path, init) => { const from = performance.now(), response = await fetch(`http://${at}/api/v1${path}`, init); return { status: response.status, body: await response.json(), ms: performance.now() - from }; };
  const open = async (path, authorization) => { const ws = await socket(`ws://${at}/${path}`, authorization); sockets.push(ws); return ws; };
  const f = { store, vault, server, fakes, ids, tokens, fake: k => fakes[k - 1],
    call: (path, data) => answer(path, { method: data === undefined ? 'GET' : 'POST', headers: { Authorization: 'Bearer ' + tokens.alice, ...(data === undefined ? {} : { 'Content-Type': 'application/json' }) }, body: data === undefined ? undefined : JSON.stringify(data) }),
    admin: path => answer('/admin' + path, { headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin } }),
    list: async () => Object.fromEntries((await f.call('/desktops')).body.desktops.map(desktop => [desktop.id, desktop])),
    watch: () => open('api/v1/events', 'Bearer ' + tokens.alice),
    async host(id) { const ws = await open('api/v1/hosts/channel', 'Host ' + hosts.get(id)); ws.json({ type: 'host.capabilities', capabilities }); assert.equal((await ws.take('host.capabilities.ack')).accepted, true); return ws; },
    async stream(id) { const granted = await f.call(`/desktops/${id}/connect`, { mode: 'stream' }); assert.equal(granted.status, 200, JSON.stringify(granted.body)); return open('api/v1/sessions/' + granted.body.sessionId, 'Bearer ' + tokens.alice); },
    console: id => server.relay.console.create(store.findUser('alice'), tokenHash(tokens.alice), id, { origin }), open,
    forget: () => { for (const fake of fakes) fake.forget(); },
    others: k => fakes.filter(fake => fake.k !== k).flatMap(fake => fake.requests.map(seen => fake.k + ' ' + seen.method + ' ' + seen.path)),
    audit: event => store.db.prepare('SELECT subject FROM audit_events WHERE event=? ORDER BY id').all(event).map(row => row.subject),
    async known(k) { await until(async () => { await f.call('/desktops'); return server.relay.connectionDown(k); }, `Proxmox ${k} is known not to answer`); } };
  return f;
}

test('list, one desktop, power, resources and sounds of three Proxmox servers with the same names', async t => {
  const f = await site(t); for (const fake of f.fakes) { fake.vms.get(101).status = fake.k === 2 ? 'stopped' : 'running'; fake.vms.get(100).uptime = fake.k * 1000; }
  f.fake(3).vms.get(100).audio0 = 'device=ich9-intel-hda,driver=none';
  const listed = await f.list();
  for (const k of [1, 2, 3]) assert.deepEqual([listed[f.ids(k, 100)].powerState, listed[f.ids(k, 101)].powerState, Math.floor(listed[f.ids(k, 100)].resources.uptimeSeconds / 1000)], ['running', k === 2 ? 'stopped' : 'running', k]);
  assert.equal(JSON.stringify(listed).includes('지점'), false, 'an app is told nothing of the servers');
  await until(async () => { const now = await f.list(); return [1, 2, 3].every(k => now[f.ids(k, 100)].audio?.state === (k === 3 ? 'present' : 'absent')); }, 'the sound of each');
  const resources = (await f.admin('/resources')).body;
  assert.deepEqual(resources.proxmox, { configured: true, reachable: true, connections: ['본사', '지점', '연구소'].map((name, index) => ({ connection: index + 1, name, reachable: true, off: false })) });
  assert.deepEqual(resources.nodes.map(({ connection, node, running, vcpusAssigned }) => [connection, node, running, vcpusAssigned]), [[1, 'pve', 2, 8], [2, 'pve', 1, 4], [3, 'pve', 2, 8]]);
  assert.deepEqual(resources.desktops.map(({ id, connection }) => [id, connection]).sort(), [[1, 100], [1, 101], [2, 100], [3, 100], [3, 101]].map(([k, vmid]) => [f.ids(k, vmid), k]).sort());
  f.forget(); const started = await f.call(`/desktops/${f.ids(2, 101)}/power`, { action: 'start' });
  assert.equal(started.status, 202, JSON.stringify(started.body)); assert.equal(f.fake(2).asked('status/start', 101).length, 1);
  assert.deepEqual(f.fakes.filter(fake => fake.k !== 2).flatMap(fake => fake.asked('status/start')), []); assert.equal(f.fake(1).vms.get(101).status, 'running');
});

test('with one of three silent, lists and resources wait once and then no more, streams start at once, and its return reaches an open list', async t => {
  const f = await site(t); await f.fake(2).set('silent');
  const first = await f.call('/desktops'); assert.ok(first.ms < 1500, `the first list took ${first.ms} ms`);
  await f.known(2);
  for (const path of ['/desktops', '/desktops/' + f.ids(1, 100), '/desktops/' + f.ids(2, 100)]) { const { ms, status } = await f.call(path); assert.equal(status, 200); assert.ok(ms < 500, `${path} took ${ms} ms`); }
  const resources = await f.admin('/resources'); assert.ok(resources.ms < 500, `resources took ${resources.ms} ms`);
  assert.deepEqual(resources.body.proxmox.connections.map(({ reachable }) => reachable), [true, false, true]); assert.equal(resources.body.proxmox.reachable, true);
  const listed = await f.list(), down = listed[f.ids(2, 100)];
  assert.deepEqual([down.powerState, down.powerCanForceStop, down.vmState], ['unknown', false, 'unknown']); assert.equal(down.powerError, 'proxmox_unreachable');
  const refused = await f.call(`/desktops/${f.ids(2, 100)}/power`, { action: 'reboot' }); assert.equal(refused.body.error.code, 'power_status_unavailable'); assert.ok(refused.ms < 500, `the refusal took ${refused.ms} ms`);
  // A connected Host streams whatever Proxmox does, and nobody asks the silent one first.
  for (const k of [2, 1]) {
    const id = f.ids(k, 100), host = await f.host(id); f.forget();
    const start = await timed(async () => { await f.stream(id); return host.take('session.start'); });
    assert.ok(start.ms < 900, `a stream of ${k} took ${start.ms} ms`);
    assert.equal(start.value.consoleProfile?.machineUuid, k === 1 ? machineUuid(1, 100) : undefined); assert.deepEqual(f.fake(2).asked('config'), []);
  }
  assert.deepEqual(f.audit('stream_console_unverified'), [f.ids(2, 100) + ':proxmox_unreachable']);
  // An app with an open list asks for nothing any more: it is told that something changed, and then finds it there.
  const watcher = await f.watch(), state = () => f.store.db.prepare('SELECT pve_power_status FROM desktops WHERE id=?').get(f.ids(2, 101)).pve_power_status; await until(() => watcher.messages.some(message => message.type === 'desktops.ready'), 'the open list'); await delay(1500);
  f.fake(2).vms.get(101).status = 'stopped'; watcher.messages.length = 0; await f.fake(2).set('ok');
  await until(() => state() === 'stopped', 'it is read again'); await until(() => watcher.messages.some(message => message.type === 'desktops.changed'), 'word of it');
  assert.equal((await f.list())[f.ids(2, 101)].powerState, 'stopped');
});

test('the proof of a stream is asked of the Proxmox of its desktop, each of them', async t => {
  const f = await site(t, { vmids: [100] });
  await f.list(); await delay(50);
  for (const k of [3, 1, 2]) {
    const host = await f.host(f.ids(k, 100)); f.forget(); await f.stream(f.ids(k, 100));
    assert.equal((await host.take('session.start')).consoleProfile.machineUuid, machineUuid(k, 100)); assert.deepEqual(f.others(k).filter(line => !line.includes('/status/current')), []); assert.equal(f.fake(k).asked('config', 100).length, 1);
  }
});

test('a Console is opened in the Proxmox of its desktop, ends with the settings of its own only, and is refused at once where nobody answers', async t => {
  const f = await site(t); await f.list();
  f.forget(); const grant = await f.console(f.ids(2, 100)), ws = await f.open('relay/console/' + grant.id, 'Bearer ' + f.tokens.alice);
  ws.json({ type: 'console-auth', ticket: grant.ticket }); await until(() => f.fake(2).consoles.length, 'the screen of the VM');
  assert.equal(f.fake(2).asked('vncproxy', 100).length, 1); assert.equal(f.fake(2).asked('vncwebsocket', 100).length, 1); assert.equal(f.others(2).some(line => line.includes('vnc') || line.includes('permissions')), false);
  f.store.transaction(() => saveConnection(f.store, 1, f.vault.seal(f.fake(1).settings({ expiresAt: '2031-01-01T00:00:00Z' })))); await delay(200);
  const open = f.server.relay.console.grants.get(grant.id); assert.equal(open.closed, false, 'another connection was saved');
  f.store.transaction(() => saveConnection(f.store, 2, f.vault.seal(f.fake(2).settings({ secret: 'several-fixture-secret-2', endpoint: f.fake(2).settings().endpoint + '/' })))); await until(() => open.closed, 'the end with its own settings');
  await f.fake(3).set('refused'); await f.known(3); f.fake(3).forget();
  const refusal = await timed(() => assert.rejects(f.console(f.ids(3, 100)), error => error.code === 'console_unavailable' && error.status === 409)); assert.ok(refusal.ms < 500, refusal.ms + ' ms');
});

test('the Consoles that wait for a silent Proxmox leave the eight of another one free', async t => {
  const f = await site(t, { count: 2, vmids: Array.from({ length: 9 }, (_, index) => 100 + index), patienceMs: 3000 }); await f.list();
  const people = Array.from({ length: 5 }, (_, index) => { const name = 'user' + index; f.store.addUser({ name, role: 'user', passwordHash: 'fixture' }); const hash = tokenHash(newToken()); f.store.createSession(f.store.findUser(name), hash, Date.now(), 3600000, 'client'); for (const k of [1, 2]) for (let vmid = 100; vmid < 109; vmid++) f.store.assign(name, f.ids(k, vmid)); return { user: f.store.findUser(name), hash }; });
  await f.fake(1).set('silent'); const create = (person, k, vmid) => f.server.relay.console.create(people[person].user, people[person].hash, f.ids(k, vmid), { origin });
  const waiting = Array.from({ length: 8 }, (_, index) => create(index >> 1, 1, 100 + index).then(() => 'open', error => error.code)); await delay(30);
  assert.equal(f.server.relay.console.grants.size, 8); await assert.rejects(create(4, 1, 108), error => error.code === 'console_limit_reached');
  const other = await create(4, 2, 100); assert.ok(other.ticket); assert.deepEqual([...new Set(await Promise.all(waiting))], ['console_unavailable']);
});

test('a connection that is switched off: no Console and no power for its desktops, and a stream as ever', async t => {
  const f = await site(t, { count: 2 }), id = f.ids(2, 100), host = await f.host(id);
  await until(async () => { const now = await f.list(); return now[id].audio && now[f.ids(2, 101)].audio; }, 'everything of it was read'); // (nothing is on its way)
  f.store.transaction(() => useConnection(f.store, 2, false)); f.forget();
  const listed = await f.list();
  assert.deepEqual(['powerState', 'powerStale', 'powerError', 'canConnect', 'vmState', 'consoleRelayProtocol', 'consoleBrowserProtocol', 'consoleWebViewProtocol'].map(key => listed[id][key]), ['unknown', true, 'proxmox_not_configured', true, 'ready', undefined, undefined, undefined]);
  assert.equal(listed[f.ids(1, 100)].powerState, 'running'); assert.ok(listed[f.ids(1, 100)].consoleRelayProtocol);
  await assert.rejects(f.console(id), error => error.code === 'proxmox_not_configured' && error.status === 409);
  assert.equal((await f.call(`/desktops/${id}/power`, { action: 'reboot' })).body.error.code, 'power_status_unavailable');
  await f.stream(id); assert.equal((await host.take('session.start')).consoleProfile, undefined);
  const resources = (await f.admin('/resources')).body; assert.deepEqual(resources.proxmox.connections.map(({ reachable, off }) => [reachable, off]), [[true, false], [null, true]]);
  assert.deepEqual([...new Set(resources.desktops.map(desktop => desktop.connection))], [1]);
  assert.deepEqual(f.fake(2).requests, []);
  // Settings that cannot be opened (sealed with another key) are told to an app in the same words.
  f.store.transaction(() => { useConnection(f.store, 2, true); saveConnection(f.store, 2, new Vault(randomBytes(32)).seal(f.fake(2).settings())); });
  assert.equal((await f.list())[id].powerError, 'proxmox_not_configured'); await assert.rejects(f.console(f.ids(2, 101)), error => error.code === 'proxmox_not_configured'); assert.deepEqual(f.fake(2).requests, []);
});

test('a Host of the second Proxmox is registered with a code that only its own Proxmox can confirm', async t => {
  const f = await site(t, { count: 2 }), { relay } = f.server, desktop = { ...f.store.db.prepare('SELECT * FROM desktops WHERE id=?').get(f.ids(2, 100)) }; f.forget();
  const { code } = await relay.createEnrollment(desktop, 'fixture'); assert.deepEqual([f.fake(2).asked('config', 100).length, f.others(2)], [1, []]);
  await assert.rejects(relay.enroll({ code, machineUuid: machineUuid(1, 100), hostname: 'A', version: '1.1.124' }), error => error.code === 'host_machine_mismatch');
  f.forget(); assert.ok((await relay.enroll({ code, machineUuid: machineUuid(2, 100), hostname: 'A', version: '1.1.124' })).hostToken); assert.deepEqual(f.others(2), []); assert.equal(f.fake(2).asked('config', 100).length, 1);
});

// --- without the server -----------------------------------------------------------
async function parts(t, { count = 2, vmids, patienceMs = 800 }) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)); t.after(() => store.close());
  const fakes = await severalProxmox(t, count, { vmids }), ids = connectAll(store, vault, fakes), proxmox = new QuickProxmox({ patienceMs });
  const power = new PowerControl({ store, vault, proxmox, cacheMs: 50, answerMs: 300, askMs: 200, hushMs: patienceMs + 100 });
  return { store, vault, fakes, ids, proxmox, power };
}

test('twenty silent VMs with the lowest numbers do not take the turn of a sound in another Proxmox', async t => {
  const f = await parts(t, { vmids: Array.from({ length: 20 }, (_, index) => 100 + index), patienceMs: 500 }), [a, b] = f.fakes;
  b.vms.set(900, { ...b.vms.get(100), uuid: machineUuid(2, 900), audio0: 'device=ich9-intel-hda' }); f.store.syncProxmox([...b.vms].map(([vmid, vm]) => ({ vmid, node: 'pve', name: vm.name, status: 'running', machineUuid: vm.uuid })), 'fixture', Date.now(), 2);
  await a.set('silent'); const audio = new VmAudioControl({ store: f.store, vault: f.vault, proxmox: f.proxmox, relay: {} }), viewer = { id: 1 };
  const look = setInterval(() => void audio.refreshStale(), 50); t.after(() => clearInterval(look));
  const read = await timed(() => until(() => audio.listView(f.ids(2, 900), viewer), 'the sound of the last VM of the second one')); clearInterval(look);
  assert.equal(read.value.state, 'present'); assert.ok(read.ms < 3000, read.ms + ' ms: twenty silent ones alone take ten seconds'); assert.equal(audio.listView(f.ids(1, 100), viewer), undefined);
  // Known to be silent it is not asked at all.
  audio.silent = n => n === 1; audio.failed.clear(); await Promise.all(audio.refreshing.values()); a.forget(); await audio.refreshStale(); assert.deepEqual(a.requests, []);
});

test('a guest agent that one Proxmox refuses is still asked in another, and the watched VMs of a silent one leave its seats', async t => {
  const f = await parts(t, { vmids: [100, 101] }), [a, b] = f.fakes; await f.power.refresh(); a.rights = { 'VM.Audit': 1 }; for (const fake of f.fakes) fake.vms.get(100).uptime = 5;
  const relay = { hostConnected: () => false, hostReady: () => false, hasSession: () => false }, options = { store: f.store, power: f.power, relay, watchMs: 300, schedule: [20] };
  const states = new VmStates(options); t.after(() => states.close());
  await Promise.all([1, 2].map(k => states.powerEvent(f.ids(k, 100))));
  assert.deepEqual([states.agentRefused(1), states.agentRefused(2)], [true, false]); assert.equal(a.asked('agent/ping').length, 1); assert.ok(b.asked('agent/ping').length > 1);
  assert.deepEqual([states.agentUp(f.ids(1, 100)), states.agentUp(f.ids(2, 100))], [false, true]); states.resetAgentDenial(1); assert.equal(states.agentRefused(1), false);
  const full = new VmStates({ ...options, maxWatches: 1, sleep: () => new Promise(() => {}) }); t.after(() => full.close());
  assert.ok(full.watch(f.ids(1, 100))); assert.equal(full.watch(f.ids(1, 101)), undefined, 'its own share is used up'); assert.ok(full.watch(f.ids(2, 100)));
});

test('the refused certificates of several Proxmox servers are remembered side by side', () => {
  let now = Date.parse('2027-01-01T00:00:00Z'); const health = new ProxmoxHealth({ now: () => now }), at = name => ({ endpoint: `https://${name}.example:8006`, ca: '', fingerprint: null });
  health.observe(at('a'), { code: 'CERT_HAS_EXPIRED' }); now += 1000; health.observe(at('b'), { code: 'DEPTH_ZERO_SELF_SIGNED_CERT' }); now += 1000; health.observe(at('a'), { code: 'CERT_HAS_EXPIRED' });
  assert.deepEqual(health.status(at('a')), { kind: 'expired', since: '2027-01-01T00:00:00.000Z', lastAt: '2027-01-01T00:00:02.000Z' }); assert.equal(health.status(at('b')).kind, 'untrusted');
  health.reached(at('b')); assert.equal(health.status(at('b')), null); assert.equal(health.status(at('a')).kind, 'expired'); assert.ok(health.answeredAt(at('b')) > 0); assert.equal(health.answeredAt(at('a')), -Infinity);
  for (let index = 0; index < 200; index++) health.observe(at('tried' + index), { code: 'CERT_HAS_EXPIRED' }); assert.ok(health.failures.size <= 64);
});
