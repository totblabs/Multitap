import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes, randomUUID } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { wakeRelay } from '../src/pc-power.mjs';

// wake-relay-v1 through the real broker routes and fake Host channels: a broker that cannot broadcast on the PC's
// network (wakeBlocked, as a Docker install) asks connected Hosts on that network to send the packet. No packet is
// ever sent here: the broker's own send is a recording stub and the "Hosts" are this test's WebSockets.
const origin = 'https://pc-wake-relay.invalid';
const mac = 'D8:BB:C1:12:34:56';
const home = '373c0959a77596d8e3462cc7cf80156f', office = '1aff818e6d051510df9dea12a67f978f', other = 'ffffffffffffffffffffffffffffffff';
const caps = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };
const names = ['tower', 'one', 'two', 'three', 'four'];
const pcs = Object.fromEntries(names.map((name, index) => [name, { uuid: `a1234567-89ab-cdef-8123-0123456789a${index}`, id: `pc-a1234567-89ab-cdef-8123-0123456789a${index}`, name: name.toUpperCase() }]));
const tower = pcs.tower.id;
const hello = (networks, own = [], wake = [{ mac, wakeEnabled: true, magicPacket: true }]) => ({ type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake, relay: { protocol: 'wake-relay-v1', networks, own } });

async function fixture(t, { blocked = true, relayMs = 5000, wakeMs = 240000, sendWake } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const tokens = {};
  for (const [name, role, purpose] of [['admin', 'admin', 'admin'], ['alice', 'user', 'client']]) { store.addUser({ name, passwordHash: 'fixture', role }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, purpose); }
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  // Approved physical PCs exactly as local-pc.mjs records one.
  const now = Date.now();
  for (const pc of Object.values(pcs)) {
    pc.token = newToken(); pc.hostId = randomUUID();
    store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc','fixture','Windows',1,?)").run(pc.id, pc.name, now);
    store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(pc.hostId, pc.id, tokenHash(pc.token), pc.name, pc.uuid, '1.1.99', now);
    store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(pc.id, pc.hostId, pc.uuid, now, 'fixture');
  }
  store.replaceVmAssignments('alice', [tower], 'fixture');
  const woken = [];
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox: { inventory: async () => [] },
    relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, pcPowerOptions: { tickMs: 10, wakeMs, relayMs, sendWake: sendWake ?? (async macs => { woken.push(macs); return macs.length; }), wakeBlocked: () => blocked ? 'NO_LAN_SENDER' : null }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const client = async (method, path, body) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens.alice, ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    const text = await response.text();
    return { status: response.status, body: JSON.parse(text), text };
  };
  const inventory = async () => (await (await fetch(base + '/api/v1/admin/inventory', { headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin } })).json());
  async function host(name, message) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + pcs[name].token, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
    await once(ws, 'open');
    const queue = [], waiting = [];
    ws.on('message', data => { const value = JSON.parse(data.toString()); const index = waiting.findIndex(w => w.predicate(value)); if (index < 0) queue.push(value); else { const w = waiting.splice(index, 1)[0]; clearTimeout(w.timer); w.resolve(value); } });
    ws.json = value => ws.send(JSON.stringify(value));
    ws.take = (predicate, ms = 2000) => { const index = queue.findIndex(predicate); if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]); return new Promise((resolve, reject) => { waiting.push({ predicate, resolve, timer: setTimeout(() => reject(new Error('No such Host message')), ms) }); }); };
    ws.none = async (predicate, ms = 150) => { await new Promise(resolve => setTimeout(resolve, ms)); assert.equal(queue.some(predicate), false); };
    if (message) ws.json(message);
    ws.json({ type: 'host.capabilities', capabilities: caps }); await ws.take(v => v.type === 'host.capabilities.ack');
    t.after(() => ws.terminate());
    return ws;
  }
  const listed = async () => (await client('GET', '/desktops')).body.desktops.find(d => d.id === tower);
  const until = async (read, predicate, label) => { for (let i = 0; i < 300; i++) { const value = await read(); if (predicate(value)) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out waiting for ' + label); };
  const task = id => async () => (await client('GET', `/desktops/${tower}/power/tasks/${id}`)).body;
  // The tower told its wake address and its own network, then went off.
  const sleep = async (own = [home]) => { const ws = await host('tower', hello(own, own)); await ws.take(v => v.type === 'host.wake.ready'); ws.close(); await until(listed, d => d?.host?.connected === false, 'the tower offline'); };
  const relay = async (name, networks) => { const ws = await host(name, hello(networks, [], [])); await ws.take(v => v.type === 'host.wake.ready'); return ws; };
  const start = () => client('POST', `/desktops/${tower}/power`, { action: 'start' });
  const audit = () => store.auditLog().map(row => `${row.event}:${row.subject}`);
  return { store, client, host, listed, until, task, sleep, relay, start, audit, woken, inventory, power: server.relay.pcPower };
}

test('the relay field of a hello is exactly a protocol, the networks and the own ones among them', () => {
  assert.deepEqual(wakeRelay({ protocol: 'wake-relay-v1', networks: [home, office], own: [home] }), { networks: [home, office], own: [home] });
  assert.deepEqual(wakeRelay({ protocol: 'wake-relay-v1', networks: [], own: [] }), { networks: [], own: [] });
  for (const bad of [null, [], 'x', { protocol: 'wake-relay-v2', networks: [], own: [] }, { protocol: 'wake-relay-v1', networks: [home] }, { protocol: 'wake-relay-v1', networks: [home], own: [office] },
    { protocol: 'wake-relay-v1', networks: [home.toUpperCase()], own: [] }, { protocol: 'wake-relay-v1', networks: ['192.168.0.0/24'], own: [] }, { protocol: 'wake-relay-v1', networks: [home, home], own: [] },
    { protocol: 'wake-relay-v1', networks: Array.from({ length: 9 }, (_, index) => String(index).repeat(32)), own: [] }, { protocol: 'wake-relay-v1', networks: [home], own: [], gateway: 'AA:BB:CC:DD:EE:FF' }, { protocol: 'wake-relay-v1', networks: home, own: [] }])
    assert.equal(wakeRelay(bad), null, JSON.stringify(bad));
});

test('A Host that names its networks is told the broker reads them; one that names none is told nothing and a broken list stores nothing', async t => {
  const f = await fixture(t);
  const told = await f.host('tower', hello([home, office], [home]));
  assert.deepEqual(await told.take(v => v.type === 'host.wake.ready'), { type: 'host.wake.ready', protocol: 'wake-relay-v1' });
  assert.deepEqual(JSON.parse(f.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(tower).networks), [home]);
  // The networks again (a Host tells them when they change): the PC's own ones are replaced.
  told.json(hello([office], [office]));
  await told.take(v => v.type === 'host.wake.ready');
  await f.until(async () => f.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(tower).networks, value => value === JSON.stringify([office]), 'the new network');
  // A hello that names no network of the PC's own (its adapter is down at that moment) keeps the last one named.
  told.json(hello([], []));
  await told.take(v => v.type === 'host.wake.ready');
  told.json(hello([home], []));
  await told.take(v => v.type === 'host.wake.ready');
  assert.deepEqual(JSON.parse(f.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(tower).networks), [office]);
  // A hello without the field (a Host that could not read its networks now) keeps what was told.
  told.json({ type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [{ mac, wakeEnabled: true, magicPacket: true }] });
  await told.none(v => v.type === 'host.wake.ready');
  assert.deepEqual(JSON.parse(f.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(tower).networks), [office]);
  // A Host before wake-relay-v1 is told nothing and is nobody's relay.
  const old = await f.host('one', { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [] });
  await old.none(v => v.type === 'host.wake.ready');
  // A relay field that is not exactly the protocol's: the whole hello is left unread.
  const broken = await f.host('two', { ...hello([home], []), relay: { protocol: 'wake-relay-v1', networks: [home], own: [], extra: 1 } });
  await broken.none(v => v.type === 'host.wake.ready');
  assert.equal(f.store.db.prepare('SELECT count(*) n FROM pc_wake WHERE desktop_id=?').get(pcs.two.id).n, 0);
  told.close(); await f.until(f.listed, d => d?.host?.connected === false, 'the tower offline');
  // On the tower's network now: nobody (one is old, two's hello was not read). The tower named its network, so
  // the list says that what is missing is a Host on it.
  assert.equal((await f.listed()).pcPower.wakeSender, 'none');
  assert.equal((await f.listed()).pcPower.wakeNetwork, 'known');
});

test('A broker that cannot send asks a connected Host on the PC\'s network: the list names who sends, the Host gets the address and the shared network, and its answer is what "sent" means', async t => {
  const f = await fixture(t);
  await f.sleep();
  // Nobody on its network yet: the broker itself cannot send, and the list says nobody would.
  assert.deepEqual((await f.listed()).pcPower, { protocol: 'pc-power-v1', actions: ['start'], wake: true, wakeSender: 'none', wakeNetwork: 'known', busy: false });
  const stranger = await f.relay('two', [office, other]);
  assert.equal((await f.listed()).pcPower.wakeSender, 'none', 'a Host on another network does not help');
  // Asked all the same, it ends at once as before: nothing reaches the Host on the other network.
  const refused = await f.start();
  assert.deepEqual([refused.body.powerTask.status, refused.body.powerTask.exitStatus], ['stopped', 'wake_send_failed']);
  assert.ok(f.audit().includes(`pc_wake_failed:${tower}:NO_LAN_SENDER`));
  await stranger.none(v => v.type === 'host.wake.request');
  const relay = await f.relay('one', [office, home]);
  const offered = await f.until(f.listed, d => d.pcPower.wakeSender === 'host', 'a Host that sends');
  assert.deepEqual(offered.pcPower.actions, ['start']);
  const started = await f.start();
  assert.equal(started.status, 202); assert.equal(started.body.powerTask.status, 'submitted');
  assert.doesNotMatch(started.text, /D8[:-]BB/i, 'no client sees the address');
  const request = await relay.take(v => v.type === 'host.wake.request');
  assert.deepEqual(request, { type: 'host.wake.request', requestId: started.body.powerTask.id, macs: [mac], networks: [home] });
  await stranger.none(v => v.type === 'host.wake.request');
  assert.equal(f.woken.length, 0, 'the broker handed nothing to its bridge');
  assert.ok(!f.audit().some(row => row.startsWith('pc_wake_sent')), 'nothing counts as sent before the Host says so');
  relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: 6, code: '' });
  const running = await f.until(f.task(request.requestId), v => v.powerTask.status === 'running', 'sent');
  assert.equal(running.powerBusy, true);
  assert.ok(f.audit().includes(`pc_wake_sent:${tower}:host:${pcs.one.id}`));
  // The PC comes back: the wake ends as with a broker that sent it itself.
  await f.host('tower', hello([home], [home]));
  const done = await f.until(f.task(request.requestId), v => v.powerTask.status === 'stopped', 'online');
  assert.equal(done.powerTask.exitStatus, 'OK');
  assert.ok(f.audit().includes(`pc_wake_online:${tower}`));
});

test('A relay Host that sent nothing, or said nothing, ends the wake as not sent with its reason', async t => {
  const f = await fixture(t);
  await f.sleep();
  const relay = await f.relay('one', [home]);
  for (const [answer, reason] of [[{ sent: 0, code: 'no_network' }, 'RELAY_NO_NETWORK'], [{ sent: 0, code: 'send_failed' }, 'RELAY_SEND_FAILED'], [{ sent: 0, code: 'C:\\Windows' }, 'RELAY_FAILED'], [null, 'RELAY_NO_ANSWER']]) {
    // Only the wake nobody answers ends by the wait; the answered ones must not race it on a slow machine.
    f.power.relayMs = answer ? 5000 : 150;
    const started = await f.start();
    assert.equal(started.body.powerTask.status, 'submitted', reason);
    const request = await relay.take(v => v.type === 'host.wake.request');
    // Answers that are not this wake's count for nothing.
    relay.json({ type: 'host.wake.result', requestId: randomUUID(), sent: 6, code: '' });
    relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: -1, code: '' });
    relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: '6', code: '' });
    if (answer) relay.json({ type: 'host.wake.result', requestId: request.requestId, ...answer });
    const ended = await f.until(f.task(request.requestId), v => v.powerTask.status !== 'submitted', reason);
    assert.deepEqual([ended.powerTask.status, ended.powerTask.exitStatus], ['stopped', 'wake_send_failed'], reason);
    assert.ok(f.audit().includes(`pc_wake_failed:${tower}:${reason}`), reason + ' ' + JSON.stringify(f.audit()));
    // A late answer to a wake that ended changes nothing.
    relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: 6, code: '' });
    await new Promise(resolve => setTimeout(resolve, 30));
    assert.equal((await f.task(request.requestId)()).powerTask.exitStatus, 'wake_send_failed');
  }
  assert.ok(!f.audit().some(row => row.startsWith('pc_wake_sent')));
  assert.equal(f.woken.length, 0);
});

test('Three Hosts at most are asked, one that sent is enough, and a Host that was not asked cannot answer', async t => {
  const f = await fixture(t);
  await f.sleep();
  const relays = [];
  for (const name of ['one', 'two', 'three', 'four']) relays.push(await f.relay(name, [home]));
  // The console tells how many would be asked, not how many are there.
  assert.equal((await f.inventory()).desktops.find(d => d.id === tower).wake.route.relays, 3);
  const started = await f.start();
  const asked = [];
  for (const [index, relay] of relays.entries()) { try { await relay.take(v => v.type === 'host.wake.request', 200); asked.push(index); } catch { /* not asked */ } }
  assert.equal(asked.length, 3, 'three of four');
  const idle = relays.find((_, index) => !asked.includes(index));
  const id = started.body.powerTask.id;
  // The one that was not asked says it sent: that is not an answer.
  idle.json({ type: 'host.wake.result', requestId: id, sent: 6, code: '' });
  relays[asked[0]].json({ type: 'host.wake.result', requestId: id, sent: 0, code: 'send_failed' });
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.equal((await f.task(id)()).powerTask.status, 'submitted', 'one failure of three is not the end, and the unasked answer did not count');
  relays[asked[1]].json({ type: 'host.wake.result', requestId: id, sent: 6, code: '' });
  await f.until(f.task(id), v => v.powerTask.status === 'running', 'sent by the second');
  relays[asked[2]].json({ type: 'host.wake.result', requestId: id, sent: 6, code: '' });
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.equal(f.audit().filter(row => row.startsWith('pc_wake_sent')).length, 1, 'recorded once');
});

test('A broker that sends itself asks the Hosts too; their failure does not undo its own send, and their send covers its failure', async t => {
  {
    const f = await fixture(t, { blocked: false });
    await f.sleep();
    assert.deepEqual((await f.listed()).pcPower, { protocol: 'pc-power-v1', actions: ['start'], wake: true, wakeSender: 'server', busy: false }, 'the broker sends, with or without a relay');
    const relay = await f.relay('one', [home]);
    const started = await f.start();
    assert.equal(started.body.powerTask.status, 'running');
    assert.deepEqual(f.woken, [[mac]]);
    const request = await relay.take(v => v.type === 'host.wake.request');
    relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: 0, code: 'send_failed' });
    await new Promise(resolve => setTimeout(resolve, 50));
    assert.equal((await f.task(request.requestId)()).powerTask.status, 'running');
    assert.ok(f.audit().includes(`pc_wake_sent:${tower}`));
  }
  {
    const f = await fixture(t, { blocked: false, sendWake: async () => { throw Object.assign(new Error('wake_send_failed'), { reason: 'EPERM' }); } });
    await f.sleep();
    // No relay: the broker's own failure is the end, as before.
    const alone = await f.start();
    assert.deepEqual([alone.body.powerTask.status, alone.body.powerTask.exitStatus], ['stopped', 'wake_send_failed']);
    assert.ok(f.audit().includes(`pc_wake_failed:${tower}:EPERM`));
    const relay = await f.relay('one', [home]);
    const started = await f.start();
    assert.equal(started.body.powerTask.status, 'submitted');
    const request = await relay.take(v => v.type === 'host.wake.request');
    relay.json({ type: 'host.wake.result', requestId: request.requestId, sent: 6, code: '' });
    await f.until(f.task(request.requestId), v => v.powerTask.status === 'running', 'sent by the Host');
    assert.ok(f.audit().includes(`pc_wake_sent:${tower}:host:${pcs.one.id}`));
  }
});

test('The administrator sees how the wake signal would leave now', async t => {
  const f = await fixture(t);
  // A PC whose Host is from before wake-relay-v1: its network is not known.
  const old = await f.host('tower', { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [{ mac, wakeEnabled: true, magicPacket: true }] });
  const route = async () => (await f.inventory()).desktops.find(d => d.id === tower).wake.route;
  await f.until(route, value => value !== undefined, 'the wake report');
  assert.deepEqual(await route(), { server: false, relays: 0, network: 'untold' });
  old.close(); await f.until(f.listed, d => d?.host?.connected === false, 'the tower offline');
  await f.sleep();
  assert.deepEqual(await route(), { server: false, relays: 0, network: 'known' });
  const relay = await f.relay('one', [home]); await f.relay('two', [home, office]); await f.relay('three', [office]);
  assert.deepEqual(await route(), { server: false, relays: 2, network: 'known' });
  relay.close();
  await f.until(route, value => value.relays === 1, 'one relay left');
  assert.deepEqual((await f.inventory()).desktops.find(d => d.id === pcs.three.id).wake.route, { server: false, relays: 0, network: 'none' }, 'a PC whose Host names networks, and none of its own so far, has no relay');
});

test('The list tells a client why nobody would send: the PC\'s Host is too old to name its network, has named none yet, or no Host on it is connected', async t => {
  const f = await fixture(t);
  const power = async () => (await f.listed()).pcPower;
  // A Host from before wake-relay-v1 told the wake address and went off. Hosts that would send are connected, on
  // networks the broker cannot match with a PC that named none: nothing is asked, and the list says why.
  const old = await f.host('tower', { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [{ mac, wakeEnabled: true, magicPacket: true }] });
  await f.until(async () => f.store.db.prepare('SELECT count(*) n FROM pc_wake WHERE desktop_id=?').get(tower).n, n => n === 1, 'the wake report');
  old.close(); await f.until(f.listed, d => d?.host?.connected === false, 'the tower offline');
  const relay = await f.relay('one', [home]);
  assert.deepEqual(await power(), { protocol: 'pc-power-v1', actions: ['start'], wake: true, wakeSender: 'none', wakeNetwork: 'untold', busy: false });
  const refused = await f.start();
  assert.deepEqual([refused.body.powerTask.status, refused.body.powerTask.exitStatus], ['stopped', 'wake_send_failed']);
  await relay.none(v => v.type === 'host.wake.request');
  // Its new Host tells networks, and none of the PC's own so far (no cable, or no router). This hello carries no
  // adapter list at all (the Host could not read them now): the PC is still one whose Host tells networks, not
  // one whose Host is too old.
  const bare = await f.host('tower', { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], relay: { protocol: 'wake-relay-v1', networks: [], own: [] } });
  await bare.take(v => v.type === 'host.wake.ready');
  assert.equal(f.store.db.prepare('SELECT networks FROM pc_wake WHERE desktop_id=?').get(tower).networks, '[]');
  bare.close(); await f.until(f.listed, d => d?.host?.connected === false, 'the tower offline again');
  assert.equal((await power()).wakeNetwork, 'none');
  assert.equal((await power()).wakeSender, 'none');
  // It names its network: a connected Host on it sends, and the list no longer carries a reason.
  await f.sleep();
  // (The start refused above stays in the list as this account's last task.)
  const { task, ...offered } = await power();
  assert.equal(task.exitStatus, 'wake_send_failed');
  assert.deepEqual(offered, { protocol: 'pc-power-v1', actions: ['start'], wake: true, wakeSender: 'host', busy: false });
  // Without that Host the network is known and nobody is on it.
  relay.close();
  assert.equal((await f.until(power, value => value.wakeSender === 'none', 'the relay gone')).wakeNetwork, 'known');
});

// 2027-01-01: two PCs of one network, nobody else on it. The first was shut down, the second two seconds later, while the first
// was still connected. The list still called it a waker, and afterwards nothing could start either of them.
test('A PC that is being shut down is no longer counted as the one that could start another', async t => {
  const f = await fixture(t);
  f.store.replaceVmAssignments('alice', [tower, pcs.one.id], 'fixture');
  const power = async () => (await f.listed()).pcPower, ask = (id, action) => f.client('POST', `/desktops/${id}/power`, { action });
  await (await f.host('tower', hello([home], [home]))).take(v => v.type === 'host.wake.ready');
  const other = await f.host('one', hello([home], [home])); await other.take(v => v.type === 'host.wake.ready');
  assert.deepEqual((await f.until(power, v => v.wakeSender === 'host', 'the other PC as the waker')).actions, ['shutdown', 'reboot']);
  // A restart brings it back: it stays the waker.
  const again = await ask(pcs.one.id, 'reboot'); assert.equal(again.status, 202);
  const asked = await other.take(v => v.type === 'host.power.request');
  assert.equal((await power()).wakeSender, 'host', 'one that restarts');
  other.json({ type: 'host.power.result', requestId: asked.requestId, state: 'refused', code: 'machine_locked' });
  await f.until(async () => f.audit(), log => log.includes(`pc_power_refused:${pcs.one.id}:reboot:machine_locked`), 'the refusal');
  // Its shutdown, from the request on and while it is still connected: nobody would start the tower.
  assert.equal((await ask(pcs.one.id, 'shutdown')).status, 202);
  assert.deepEqual([(await power()).wakeSender, (await power()).wakeNetwork], ['none', 'known'], 'asked');
  const off = await other.take(v => v.type === 'host.power.request');
  other.json({ type: 'host.power.result', requestId: off.requestId, state: 'accepted', code: '' });
  await f.until(async () => f.audit(), log => log.includes(`pc_power_accepted:${pcs.one.id}:shutdown`), 'taken by Windows');
  assert.equal(f.store.db.prepare('SELECT count(*) n FROM pc_wake').get().n, 2);
  assert.equal((await power()).wakeSender, 'none', 'taken, and still connected');
});

test('A shutdown that Windows refused leaves the PC the waker it was', async t => {
  const f = await fixture(t);
  f.store.replaceVmAssignments('alice', [tower, pcs.one.id], 'fixture');
  const power = async () => (await f.listed()).pcPower;
  await (await f.host('tower', hello([home], [home]))).take(v => v.type === 'host.wake.ready');
  const other = await f.host('one', hello([home], [home])); await other.take(v => v.type === 'host.wake.ready');
  await f.client('POST', `/desktops/${pcs.one.id}/power`, { action: 'shutdown' });
  const off = await other.take(v => v.type === 'host.power.request');
  assert.equal((await power()).wakeSender, 'none');
  other.json({ type: 'host.power.result', requestId: off.requestId, state: 'refused', code: 'machine_locked' });
  await f.until(power, v => v.wakeSender === 'host', 'the waker again');
});

test('A broker that sends by itself names no reason beside the sender', async t => {
  const f = await fixture(t, { blocked: false, sendWake: async () => {} });
  const old = await f.host('tower', { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [{ mac, wakeEnabled: true, magicPacket: true }] });
  await f.until(async () => f.store.db.prepare('SELECT count(*) n FROM pc_wake WHERE desktop_id=?').get(tower).n, n => n === 1, 'the wake report');
  old.close(); await f.until(f.listed, d => d?.host?.connected === false, 'the tower offline');
  assert.deepEqual((await f.listed()).pcPower, { protocol: 'pc-power-v1', actions: ['start'], wake: true, wakeSender: 'server', busy: false });
});
