import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:https';
import { Proxmox } from '../src/proxmox.mjs';
import { PowerControl } from '../src/power.mjs';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { nodeCertificate } from './fixtures/node-certificate.mjs';

// The rounds that show every desktop's state while somebody looks at the list: every 5 s one request a VM over at most four
// connections, and once in 45 s what each VM is. A real HTTPS server stands in for Proxmox and counts what it is asked.
const pinned = nodeCertificate('pve.other.example'), named = nodeCertificate('pve.named.example', { address: '127.0.0.1' });
const uuidOf = vmid => '12345678-1234-4234-8234-' + String(vmid).padStart(12, '0');

// later: that many of the VMs are not registered yet.
async function fixture(t, count, { certificate = pinned, later = 0 } = {}) {
  const vmids = Array.from({ length: count }, (_, index) => 710 + index);
  const machines = new Map(vmids.map(vmid => [vmid, { node: 'pve-a', uuid: uuidOf(vmid), name: 'VM ' + vmid, tags: 'office', agent: '1', status: 'running' }]));
  const proxmoxServer = { requests: [], connections: 0, answer: null };
  const server = createServer({ cert: certificate.cert, key: certificate.key }, async (req, res) => {
    const match = /^\/api2\/json\/nodes\/([^/]+)\/qemu\/(\d+)\/(config\?current=1|status\/current|status\/start)$/.exec(req.url), vm = match && machines.get(Number(match[2]));
    const seen = { vmid: Number(match?.[2]), what: match?.[3].split('?')[0], method: req.method, socket: req.socket.number, onSocket: ++req.socket.asked };
    proxmoxServer.requests.push(seen);
    for await (const _ of req) { /* the body of a POST */ }
    if (await proxmoxServer.answer?.(seen, req, res)) return;
    const send = (status, data) => { res.writeHead(status, { 'Content-Type': 'application/json', ...(status >= 400 ? { Connection: 'close' } : {}) }); res.end(JSON.stringify({ data })); };
    if (!vm || vm.node !== match[1]) return send(500, null);
    if (seen.what === 'config') return send(200, { name: vm.name, ostype: 'win11', smbios1: 'uuid=' + vm.uuid, tags: vm.tags, agent: vm.agent });
    if (seen.what === 'status/start') return send(200, 'UPID:pve-a:0001:0002:0003:qmstart:' + match[2] + ':fixture@pve!test:');
    send(200, { status: vm.status, cpus: 4, cpu: 0.25, maxmem: 8192, mem: 4096, uptime: 30 });
  });
  server.on('secureConnection', socket => { socket.number = ++proxmoxServer.connections; socket.asked = 0; });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise(resolve => { server.close(resolve); server.closeAllConnections(); }));
  proxmoxServer.open = () => new Promise(resolve => server.getConnections((_, open) => resolve(open)));

  const store = new Store(':memory:'), vault = new Vault(Buffer.alloc(32, 19)); t.after(() => store.close());
  const actor = store.addUser({ name: 'operator', role: 'admin', passwordHash: 'fixture' });
  const config = { endpoint: 'https://127.0.0.1:' + server.address().port, tokenId: 'fixture@pve!test', secret: 'fixture-only', ca: certificate.cert, ...(certificate === pinned ? { fingerprint: certificate.fingerprint } : {}) };
  store.syncProxmox(vmids.map(vmid => ({ vmid, node: 'pve-a', name: 'VM ' + vmid, status: 'stopped' })), actor);
  const settings = extra => store.saveSetting('proxmox', vault.seal({ ...config, ...extra }), actor); settings();
  const enroll = vmid => {
    const code = newToken(); store.issueEnrollment('pve-' + vmid, uuidOf(vmid), tokenHash(code), actor);
    store.consumeEnrollment(tokenHash(code), uuidOf(vmid), { hostname: 'fixture-host', version: '1.0.14', tokenHash: tokenHash(newToken()) });
  };
  vmids.slice(0, count - later).forEach(enroll);
  let now = Date.now(); const proxmox = new Proxmox(), power = new PowerControl({ store, vault, proxmox, now: () => now });
  const row = vmid => ({ ...store.db.prepare('SELECT pve_available AS available,pve_power_status AS status,pve_power_error AS error,pve_tags AS tags FROM desktops WHERE id=?').get('pve-' + vmid) });
  // One round, ms after the last one: how often each thing was asked and over how many new connections.
  const round = async (ms = 5000) => {
    now += ms; const before = proxmoxServer.connections; proxmoxServer.requests.length = 0;
    await power.refresh(); assert.equal(power.roundError(1), null);
    const asked = what => proxmoxServer.requests.filter(request => request.what === what).map(request => request.vmid).sort();
    return { config: asked('config'), state: asked('status/current'), connections: proxmoxServer.connections - before };
  };
  return { vmids, machines, proxmoxServer, store, actor, config, settings, proxmox, power, row, round, enroll, clock: ms => { now += ms; } };
}

test('a round asks one thing a VM over four connections at most, and what each VM is once in 45 s', async t => {
  const f = await fixture(t, 10), first = await f.round();
  assert.deepEqual([first.config, first.state], [f.vmids, f.vmids]); assert.ok(first.connections <= 4, first.connections + ' connections');
  for (let at = 5; at < 45; at += 5) {
    if (at === 20) f.machines.get(713).status = 'stopped';
    const next = await f.round();
    assert.deepEqual([next.config, next.state], [[], f.vmids], at + ' s'); assert.ok(next.connections <= 4, next.connections + ' connections');
    assert.equal(f.row(713).status, at < 20 ? 'running' : 'stopped', 'the state is of this round');
  }
  assert.deepEqual(f.row(710), { available: 1, status: 'running', error: null, tags: '["office"]' });
  assert.equal(f.store.qemuAgentOption.get('pve-710'), true);
  f.machines.get(710).tags = 'sales'; f.machines.get(710).agent = '0';
  const whole = await f.round();
  assert.deepEqual([whole.config, whole.state], [f.vmids, f.vmids], '45 s after the last time');
  assert.equal(f.row(710).tags, '["sales"]'); assert.equal(f.store.qemuAgentOption.get('pve-710'), false);
  assert.deepEqual((await f.round()).config, []);
});

test('rounds 45 s apart, with nobody looking, are whole ones', async t => {
  const f = await fixture(t, 3);
  for (let i = 0; i < 3; i++) assert.deepEqual((await f.round(45000)).config, f.vmids);
});

test('another machine under the number is found by the next whole round and stays found', async t => {
  const f = await fixture(t, 3); await f.round();
  f.machines.get(711).uuid = uuidOf(999);
  assert.deepEqual((await f.round()).config, []);
  assert.deepEqual((await f.round(40000)).config, f.vmids);
  assert.equal(f.row(711).available, 0); assert.equal(f.row(711).error, 'proxmox_machine_uuid_mismatch');
  const next = await f.round(); // it alone is asked what it is, every time, until it is itself again
  assert.deepEqual([next.config, next.state], [[711], [710, 712]]); assert.equal(f.row(711).available, 0);
  f.machines.get(711).uuid = uuidOf(711);
  assert.deepEqual((await f.round()).config, [711]); assert.deepEqual(f.row(711), { available: 1, status: 'running', error: null, tags: '["office"]' });
  assert.deepEqual((await f.round()).config, []);
});

test('another machine that any other read finds is not covered by memory', async t => {
  const f = await fixture(t, 3); await f.round();
  f.machines.get(711).uuid = uuidOf(999);
  await assert.rejects(f.proxmox.machineIdentity(f.config, 711, { node: 'pve-a', expectedUuid: uuidOf(711) }), error => error.code === 'proxmox_machine_uuid_mismatch');
  assert.deepEqual((await f.round()).config, [711]); assert.equal(f.row(711).available, 0);
});

test('a read that finds another machine while a round is on its way has the last word', async t => {
  const f = await fixture(t, 1); await f.round();
  f.machines.get(710).uuid = uuidOf(999); let held = false;
  f.proxmoxServer.answer = async seen => {
    if (seen.what !== 'status/current' || held) return false;
    held = true;
    await assert.rejects(f.proxmox.machineIdentity(f.config, 710, { node: 'pve-a', expectedUuid: uuidOf(710) }), error => error.code === 'proxmox_machine_uuid_mismatch');
    return false;
  };
  await f.round(); assert.equal(held, true); assert.equal(f.row(710).available, 0);
});

test('a VM whose state is refused is read whole in the same round, one that does not answer is not', async t => {
  const f = await fixture(t, 3); await f.round();
  f.machines.get(711).node = 'pve-b'; // moved: its old node knows neither its state nor its configuration
  const moved = await f.round();
  assert.deepEqual([moved.config, moved.state], [[711], f.vmids]);
  assert.deepEqual(f.row(711), { available: 1, status: 'unknown', error: 'proxmox_request_failed', tags: '["office"]' });
  f.machines.get(711).node = 'pve-a';
  assert.deepEqual((await f.round()).config, [711]); assert.equal(f.row(711).status, 'running');
  f.proxmoxServer.answer = (seen, req, res) => { if (seen.vmid !== 712) return false; res.destroy(); return true; };
  const silent = await f.round();
  assert.deepEqual(silent.config, []); assert.equal(f.row(712).error, 'proxmox_unreachable'); assert.equal(f.row(710).error, null);
  f.proxmoxServer.answer = null;
  assert.deepEqual((await f.round()).config, [712]); assert.equal(f.row(712).status, 'running');
});

for (const [name, certificate] of [['pinned', pinned], ['named', named]]) test('a kept connection that Proxmox closes between two answers costs no VM its state (' + name + ' certificate)', async t => {
  const f = await fixture(t, 9, { certificate }); let closed = 0;
  f.proxmoxServer.answer = (seen, req) => { if (seen.onSocket < 2 || closed >= 5) return false; closed++; req.socket.destroy(); return true; };
  await f.round(); assert.equal(closed, 5);
  for (const vmid of f.vmids) assert.deepEqual(f.row(vmid), { available: 1, status: 'running', error: null, tags: '["office"]' }, 'VM ' + vmid);
});

test('nothing sent to change a VM is sent twice when its connection closes', async t => {
  const f = await fixture(t, 1, { certificate: named }); f.machines.get(710).status = 'stopped'; await f.round();
  f.proxmoxServer.requests.length = 0;
  f.proxmoxServer.answer = (seen, req) => { if (seen.method !== 'POST') return false; req.socket.destroy(); return true; };
  await assert.rejects(f.proxmox.power(f.config, 710, 'start', { node: 'pve-a', expectedUuid: uuidOf(710) }), error => error.code === 'proxmox_unreachable');
  assert.deepEqual(f.proxmoxServer.requests.map(request => request.what), ['config', 'status/current', 'config', 'status/start']);
});

test('an action asks itself what the VM is, twice, whatever a round remembers', async t => {
  const f = await fixture(t, 2); f.machines.get(710).status = 'stopped'; await f.round(); await f.round();
  f.proxmoxServer.requests.length = 0;
  assert.equal((await f.proxmox.power(f.config, 710, 'start', { node: 'pve-a', expectedUuid: uuidOf(710) })).status, 'submitted');
  assert.deepEqual(f.proxmoxServer.requests.map(request => request.what), ['config', 'status/current', 'config', 'status/start']);
  f.machines.get(711).status = 'stopped'; f.machines.get(711).uuid = uuidOf(999);
  await assert.rejects(f.proxmox.power(f.config, 711, 'start', { node: 'pve-a', expectedUuid: uuidOf(711) }), error => error.code === 'proxmox_machine_uuid_mismatch');
});

test('other settings, a new registration and a clock set back ask what the VMs are', async t => {
  const f = await fixture(t, 3, { later: 1 }); await f.round(); assert.deepEqual((await f.round()).config, []);
  f.enroll(712); const more = await f.round();
  assert.deepEqual([more.config, more.state], [[712], f.vmids], 'only the new one'); assert.equal(f.row(712).status, 'running');
  f.settings({ secret: 'fixture-other' }); assert.deepEqual((await f.round()).config, f.vmids); assert.deepEqual((await f.round()).config, []);
  assert.deepEqual((await f.round(-3600000)).config, f.vmids, 'an hour back'); assert.deepEqual((await f.round()).config, []);
});

test('a power action and what the list says of it are not held by a clock that is set back', async t => {
  const f = await fixture(t, 1); f.machines.get(710).status = 'stopped'; await f.round(); let asked = 0;
  f.proxmox.task = async () => { asked++; return { status: 'stopped', exitStatus: 'OK' }; };
  const submitted = await f.power.submit(() => f.store.db.prepare("SELECT * FROM desktops WHERE id='pve-710'").get(), f.actor, 'start');
  assert.equal(submitted.powerBusy, true);
  f.clock(-3600000);
  assert.equal((await f.power.poll(f.power.active('pve-710'))).status, 'stopped'); assert.equal(asked, 1);
  assert.equal(f.power.view('pve-710', f.actor).powerBusy, true, 'started, and the list does not show it yet');
  f.clock(-3600000);
  assert.equal(f.power.view('pve-710', f.actor).powerBusy, false);
});

test('a certificate that is not the pinned one ends every request of a round before it is sent', async t => {
  const f = await fixture(t, 5); await f.round();
  f.settings({ fingerprint: named.fingerprint });
  const refused = await f.round(); assert.deepEqual([refused.config, refused.state], [[], []]);
  for (const vmid of f.vmids) assert.equal(f.row(vmid).error, 'proxmox_certificate_error');
  f.settings(); assert.deepEqual((await f.round()).config, f.vmids); assert.equal(f.row(710).error, null);
});

test('the connections of a round end with it', async t => {
  const f = await fixture(t, 6), round = await f.round(); assert.ok(round.connections > 0);
  for (let i = 0; i < 200 && await f.proxmoxServer.open(); i++) await new Promise(done => setTimeout(done, 10));
  assert.equal(await f.proxmoxServer.open(), 0);
});
