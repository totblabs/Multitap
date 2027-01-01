// A registered desktop follows its VM when Proxmox moves it: migration or HA
// recovery to another node, a backup restored to a new VM ID. Real Store,
// Proxmox adapter, PowerControl, Relay/ConsoleRelay and stream proof; the
// cluster is an in-memory table behind Proxmox.call. No network.
import test from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { Proxmox } from '../src/proxmox.mjs';
import { PowerControl } from '../src/power.mjs';
import { Relay } from '../src/relay.mjs';
import { HttpError } from '../src/errors.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { VmRelocation, readRegisteredInventory } from '../src/vm-relocate.mjs';
import { streamConsoleProof, streamConsoleProfileProtocol } from '../src/stream-console-profile.mjs';
import { auditEntry } from '../admin/js/timeline.js';
import { eventLabel } from '../admin/js/labels.js';

const UUID = '12345678-1234-4234-8234-123456789abc';
const OTHER = '87654321-4321-4321-8321-cba987654321';
const SECOND = '11111111-2222-4333-8444-555555555555';

// Proxmox as seen through its API: a config read of a VM that is not on the
// asked node is an HTTP error (500 "does not exist", or 595 from the proxy of
// a node that is down), both proxmox_request_failed in proxmox.mjs.
function cluster() {
  const vms = new Map(), calls = [], down = new Set(), tasks = new Map(), rights = { all: true };
  let listing = null, held = null;
  const call = async (_config, path, method = 'GET') => {
    calls.push(path);
    if (path === '/cluster/resources?type=vm') {
      if (held) await held;
      if (listing) throw new HttpError(502, listing);
      return [...vms].map(([vmid, vm]) => ({ type: 'qemu', vmid, node: vm.node, name: vm.name, template: vm.template ? 1 : 0 }));
    }
    if (path.startsWith('/access/permissions')) { const scope = decodeURIComponent(path.split('path=')[1]); return { [scope]: { 'VM.Console': 1, ...(rights.all ? { 'VM.Audit': 1 } : {}) } }; }
    // Power actions and their tasks live on the node that ran them.
    const action = /^\/nodes\/([^/]+)\/qemu\/(\d+)\/status\/(start|shutdown|reboot|stop)$/.exec(path);
    if (action && method === 'POST') {
      if (down.has(action[1])) throw new HttpError(502, 'proxmox_request_failed');
      const task = `UPID:${action[1]}:0000A1B2:0000C3D4:6756F000:qm${action[3]}:${action[2]}:fixture@pve!test:`;
      tasks.set(task, { status: 'running' }); return task;
    }
    const task = /^\/nodes\/([^/]+)\/tasks\/([^/]+)\/status$/.exec(path);
    if (task && method === 'GET') {
      const value = tasks.get(decodeURIComponent(task[2]));
      if (down.has(task[1]) || !value || decodeURIComponent(task[2]).split(':')[1] !== task[1]) throw new HttpError(502, 'proxmox_request_failed');
      return value;
    }
    const match = /^\/nodes\/([^/]+)\/qemu\/(\d+)\/(config\?current=1|status\/current)$/.exec(path);
    if (!match || method !== 'GET') assert.fail('unexpected Proxmox call ' + method + ' ' + path);
    const [, node, id, what] = match, vm = vms.get(Number(id));
    if (down.has(node) || !vm || vm.node !== node) throw new HttpError(502, 'proxmox_request_failed');
    if (what === 'status/current') return { status: vm.status ?? 'running', uptime: 5, cpus: 2, maxmem: 1024, mem: 512, cpu: 0.1 };
    return { name: vm.name, smbios1: 'uuid=' + vm.uuid, ostype: 'win11', vga: 'std', ...(vm.template ? { template: 1 } : {}) };
  };
  return { vms, calls, down, tasks, rights, call, failListing: code => { listing = code; }, holdListing: value => { held = value; },
    reads: (vmid, node) => calls.filter(path => path === `/nodes/${node}/qemu/${vmid}/config?current=1`).length,
    listings: () => calls.filter(path => path.startsWith('/cluster/resources')).length };
}

function fixture(t, { relocationOptions = {} } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  t.after(() => store.close());
  const actor = store.addUser({ name: 'operator', role: 'admin', passwordHash: 'fixture' });
  const user = store.addUser({ name: 'assigned', passwordHash: 'fixture' });
  store.syncProxmox([710, 711].map(vmid => ({ vmid, node: 'node-a', name: 'VM ' + vmid, status: 'running' })), actor);
  store.assign('assigned', 'pve-710');
  const config = { endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!test', secret: 'synthetic' };
  store.saveSetting('proxmox', vault.seal(config), actor);
  const hostToken = tokenHash(newToken()), code = tokenHash(newToken());
  store.issueEnrollment('pve-710', UUID, code, actor);
  const host = store.consumeEnrollment(code, UUID, { hostname: 'fixture', version: '1.0.60', tokenHash: hostToken });
  const pve = cluster();
  pve.vms.set(710, { node: 'node-a', uuid: UUID, name: 'desk' });
  pve.vms.set(711, { node: 'node-a', uuid: SECOND, name: 'other' });
  const api = new Proxmox(); api.call = pve.call;
  let now = Date.now();
  const relocation = new VmRelocation({ store, proxmox: api, now: () => now, ...relocationOptions });
  const power = new PowerControl({ store, vault, proxmox: api, now: () => now, relocation });
  const row = (id = 'pve-710') => ({ ...store.db.prepare('SELECT * FROM desktops WHERE id=?').get(id) });
  const snapshot = () => JSON.stringify({ assignments: store.db.prepare('SELECT * FROM assignments ORDER BY user_id,desktop_id').all(), hosts: store.db.prepare('SELECT * FROM hosts ORDER BY id').all() });
  const relocations = () => store.db.prepare("SELECT actor,subject FROM audit_events WHERE event='desktop_vm_relocated' ORDER BY id").all().map(value => ({ ...value }));
  // The administrator's Proxmox refresh (admin-http.mjs /proxmox/sync).
  const adminSync = async () => {
    const read = await readRegisteredInventory({ proxmox: api, relocation, store, conn: 1, config, revision: store.setting('proxmox'), targets: store.registeredVmTargets(), force: true });
    store.refreshRegisteredVms(1, read.targets, read.vms, actor, () => {}, now);
    return read;
  };
  return { store, vault, config, actor, user, host, hostToken, pve, api, relocation, power, row, snapshot, relocations, adminSync,
    advance: ms => { now += ms; }, refresh: () => power.refresh({ maxAgeMs: 0 }) };
}

function assertKept(f, before) {
  assert.equal(f.snapshot(), before, 'assignments, permissions and Host registration are kept');
  assert.equal(f.store.authenticateHost(f.hostToken)?.id, f.host.hostId);
  assert.equal(f.store.assignedDesktop(f.user, 'pve-710')?.id, 'pve-710');
}

test('migration to another node: the desktop follows with one listing and one config read', async t => {
  const f = fixture(t), before = f.snapshot();
  await f.refresh(); assert.equal(f.row().pve_power_status, 'running');
  f.pve.vms.get(710).node = 'node-b'; f.advance(5000);
  await f.refresh();
  assert.equal(f.row().pve_node, 'node-b'); assert.equal(f.row().pve_vmid, 710);
  assert.equal(f.row().pve_power_status, 'running'); assert.equal(f.row().pve_power_error, null); assert.equal(f.row().pve_available, 1);
  assert.equal(f.row().name, 'VM 710'); assert.equal(f.row().description, 'Proxmox VM 710');
  assertKept(f, before);
  assert.deepEqual(f.relocations(), [{ actor: 'server', subject: 'pve-710:node-a:710:node-b:710' }]);
  assert.equal(f.pve.listings(), 1); assert.equal(f.pve.reads(711, 'node-a'), 0, 'no cluster-wide config scan for the same VM ID');
  assert.deepEqual(f.store.registeredVmTargets().map(({ node, vmid }) => ({ node, vmid })), [{ node: 'node-b', vmid: 710 }]);
  // Power works at the new place.
  const status = await f.power.probe('pve-710'); assert.equal(status.node, 'node-b');
});

test('HA-like move from a node that is down, through the administrator refresh', async t => {
  const f = fixture(t), before = f.snapshot();
  f.pve.down.add('node-a'); f.pve.vms.get(710).node = 'node-c';
  const read = await f.adminSync();
  assert.deepEqual(read.relocations, [{ desktopId: 'pve-710', state: 'moved', from: { node: 'node-a', vmid: 710 }, to: { node: 'node-c', vmid: 710 } }]);
  assert.equal(f.row().pve_node, 'node-c'); assert.equal(f.row().pve_power_status, 'running'); assert.equal(f.row().pve_power_error, null);
  assertKept(f, before);
  assert.deepEqual(f.relocations(), [{ actor: 'server', subject: 'pve-710:node-a:710:node-c:710' }]);
});

test('a power task on a node that went down stops holding the desktop once it follows its VM to another node', async t => {
  // High availability recovered the VM on another node while a shutdown ran
  // on the node that failed. Every question about that task goes to the dead
  // node and fails, so the desktop stayed busy with power (no stream, Console
  // or power button) until that node came back, which can be days.
  const f = fixture(t), desktop = () => f.store.db.prepare("SELECT * FROM desktops WHERE id='pve-710'").get();
  await f.refresh();
  await f.power.submit(desktop, f.user, 'shutdown');
  assert.equal(f.power.active('pve-710')?.pve_node, 'node-a');
  f.advance(31000); await f.power.status(desktop, f.user);
  assert.ok(f.power.active('pve-710'), 'a task its node still reports running holds the desktop');
  f.pve.down.add('node-a'); f.advance(2000);
  const silent = await f.power.status(desktop, f.user);
  assert.deepEqual([silent.powerBusy, silent.powerTask.status], [true, 'running'], 'as last known: that Proxmox does not say is no failed request (proxmox-silent-v1)');
  assert.ok(f.power.active('pve-710'), 'a node that does not answer proves nothing while the VM is still there');
  // (The look at the desktop above searched for the VM too, and that is done once a minute.)
  f.pve.vms.get(710).node = 'node-c'; f.advance(60000); await f.adminSync(); assert.equal(f.row().pve_node, 'node-c');
  f.advance(2000);
  const view = await f.power.status(desktop, f.user);
  assert.equal(f.power.active('pve-710'), undefined);
  assert.equal(view.powerBusy, false); assert.equal(view.powerTask.status, 'unknown'); assert.equal(view.power.state, 'running');
  // Power works at the new place.
  const next = await f.power.submit(desktop, f.user, 'shutdown');
  assert.equal(f.power.active('pve-710')?.pve_node, 'node-c'); assert.equal(next.powerBusy, true);
});

test('backup restored to a new VM ID: same row, assignments and Host; texts the server wrote follow the number', async t => {
  const f = fixture(t), before = f.snapshot();
  f.store.db.prepare("UPDATE desktops SET name='Proxmox name' WHERE id='pve-710'").run();
  f.pve.vms.delete(710); f.pve.vms.set(725, { node: 'node-b', uuid: UUID, name: 'restored' });
  await f.refresh();
  assert.equal(f.row().pve_vmid, 725); assert.equal(f.row().pve_node, 'node-b'); assert.equal(f.row().id, 'pve-710');
  assert.equal(f.row().name, 'Proxmox name', 'a name from Proxmox or the administrator is kept');
  assert.equal(f.row().description, 'Proxmox VM 725');
  assert.equal(f.row().pve_power_status, 'running'); assert.equal(f.row().pve_available, 1);
  assertKept(f, before);
  assert.deepEqual(f.relocations(), [{ actor: 'server', subject: 'pve-710:node-a:710:node-b:725' }]);
  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM desktops WHERE pve_vmid=725').get().n, 1);
});

test('duplicate UUID or a template carrying it is ambiguous: nothing changes', async t => {
  for (const second of [{ node: 'node-a', uuid: UUID, name: 'copy' }, { node: 'node-a', uuid: UUID, name: 'template', template: true }]) {
    const f = fixture(t), before = f.snapshot(), row = f.row();
    f.pve.vms.delete(710); f.pve.vms.set(725, { node: 'node-b', uuid: UUID, name: 'restored' }); f.pve.vms.set(726, second);
    if (second.template) f.pve.vms.delete(725);
    const read = await f.adminSync();
    assert.equal(read.relocations[0].state, 'ambiguous');
    const after = f.row();
    assert.equal(after.pve_power_error, 'proxmox_request_failed');
    for (const key of ['id', 'name', 'description', 'pve_node', 'pve_vmid', 'pve_machine_uuid', 'pve_available']) assert.equal(after[key], row[key], key);
    assert.equal(f.snapshot(), before); assert.deepEqual(f.relocations(), []);
  }
});

// 1.3.0 (V3 of docs/design-multi-proxmox.md): until now the desktop stayed where the other machine is, for good.
test('VM ID reused by another VM: quarantine as before, and the desktop follows its own VM once that is found running', async t => {
  const f = fixture(t), before = f.snapshot();
  f.pve.vms.get(710).uuid = OTHER;
  await f.refresh();
  assert.equal(f.row().pve_available, 0); assert.equal(f.row().pve_power_error, 'proxmox_machine_uuid_mismatch');
  assert.equal(f.store.authenticateHost(f.hostToken), undefined);
  assert.equal(f.pve.listings(), 1); assert.deepEqual(f.relocations(), []);
  // Every VM is read for this, so not in every round and not every minute.
  f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'moved' });
  for (let n = 0; n < 8; n++) { f.advance(65000); await f.refresh(); }
  assert.equal(f.pve.listings(), 1); assert.equal(f.row().pve_vmid, 710);
  f.advance(120000); await f.refresh();
  assert.equal(f.pve.listings(), 2); assert.equal(f.row().pve_vmid, 725); assert.equal(f.row().pve_available, 1); assert.equal(f.row().pve_power_error, null);
  assertKept(f, before); assert.equal(f.relocations()[0].subject, 'pve-710:node-a:710:node-a:725');
});

test('VM ID reused by another VM: a VM that is off, two of them, a template, or VMs nobody could read move nothing', async t => {
  for (const [name, change, state] of [
    ['off: it may be a restored copy', f => { f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'copy', status: 'stopped' }); }, 'off'],
    ['two carry the UUID', f => { f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'one' }); f.pve.vms.set(726, { node: 'node-a', uuid: UUID, name: 'two', status: 'stopped' }); }, 'ambiguous'],
    ['a template', f => { f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'base', template: true }); }, 'ambiguous'],
    ['a node that does not answer', f => { f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'moved' }); f.pve.vms.set(726, { node: 'node-b', uuid: 'bbbbbbbb-2222-4333-8444-555555555555', name: 'unread' }); f.pve.down.add('node-b'); }, 'unavailable'],
    ['a token that does not see every VM', f => { f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'moved' }); f.pve.rights.all = false; }, 'unavailable'],
  ]) {
    const f = fixture(t); f.pve.vms.get(710).uuid = OTHER; change(f);
    const read = await f.adminSync(); assert.equal(read.relocations[0].state, state, name);
    assert.equal(f.row().pve_vmid, 710, name); assert.equal(f.row().pve_available, 0, name); assert.deepEqual(f.relocations(), [], name);
    const listings = f.pve.listings(); f.advance(65000); await f.refresh(); assert.equal(f.pve.listings(), listings, name + ': not again within the minutes');
  }
});

test('a VM restored under a new number that is off is not followed by itself; once it runs it is', async t => {
  const f = fixture(t); f.pve.vms.delete(710); f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'restored', status: 'stopped' });
  assert.equal((await f.adminSync()).relocations[0].state, 'off'); assert.equal(f.row().pve_vmid, 710); assert.deepEqual(f.relocations(), []);
  f.pve.vms.get(725).status = 'running'; f.advance(61000);
  assert.equal((await f.adminSync()).relocations[0].state, 'moved'); assert.equal(f.row().pve_vmid, 725);
  // The same number on another node is the same VM, whether it is on or not.
  const g = fixture(t); Object.assign(g.pve.vms.get(710), { node: 'node-b', status: 'stopped' });
  assert.equal((await g.adminSync()).relocations[0].state, 'moved'); assert.equal(g.row().pve_node, 'node-b');
});

// A second registered desktop, 711.
function second(f) {
  const code = tokenHash(newToken()), token = tokenHash(newToken()); f.store.issueEnrollment('pve-711', SECOND, code, f.actor); f.store.assign('assigned', 'pve-711');
  f.store.consumeEnrollment(code, SECOND, { hostname: 'second', version: '1.0.60', tokenHash: token }); return token;
}
test('two desktops that changed their VM IDs go together, in one transaction', async t => {
  const f = fixture(t), token = second(f), before = f.snapshot();
  f.pve.vms.set(710, { node: 'node-a', uuid: SECOND, name: 'other' }); f.pve.vms.set(711, { node: 'node-a', uuid: UUID, name: 'desk' });
  const read = await f.adminSync(); assert.deepEqual(read.relocations.map(row => row.state), ['moved', 'moved']);
  assert.equal(f.row().pve_vmid, 711); assert.equal(f.row('pve-711').pve_vmid, 710); assertKept(f, before); assert.ok(f.store.authenticateHost(token));
  assert.equal(f.row().pve_available, 1); assert.equal(f.row('pve-711').pve_available, 1);
  // Nothing of it is there when the second one fails.
  const g = fixture(t); second(g); g.pve.vms.set(710, { node: 'node-a', uuid: SECOND, name: 'other' }); g.pve.vms.set(711, { node: 'node-a', uuid: UUID, name: 'desk' });
  const place = g.store.placeVm.bind(g.store); let calls = 0; g.store.placeVm = (...args) => { if (++calls === 2) throw Error('disk full'); place(...args); };
  assert.deepEqual((await g.adminSync()).relocations.map(row => row.state), ['unavailable', 'unavailable']); assert.deepEqual([g.row().pve_vmid, g.row('pve-711').pve_vmid], [710, 711]); assert.deepEqual(g.relocations(), []);
});

test('one of two that changed their VM IDs cannot be settled: neither moves', async t => {
  const f = fixture(t); second(f);
  f.pve.vms.set(710, { node: 'node-a', uuid: SECOND, name: 'other', status: 'stopped' }); f.pve.vms.set(711, { node: 'node-a', uuid: UUID, name: 'desk' });
  assert.deepEqual((await f.adminSync()).relocations.map(row => row.state), ['conflict', 'off']); assert.deepEqual([f.row().pve_vmid, f.row('pve-711').pve_vmid], [710, 711]);
  // Each waits its time; when the first is looked for again, so is the other.
  f.pve.vms.get(710).status = 'running'; f.advance(61000); assert.deepEqual((await f.adminSync()).relocations.map(row => row.state), ['moved', 'moved']);
});

test('VM ID now on another node as another VM: replaced, nothing changes', async t => {
  const f = fixture(t), before = f.snapshot();
  f.pve.vms.set(710, { node: 'node-b', uuid: OTHER, name: 'someone else' });
  const read = await f.adminSync();
  assert.equal(read.relocations[0].state, 'replaced');
  assert.equal(f.row().pve_node, 'node-a'); assert.equal(f.row().pve_available, 1);
  assert.equal(f.snapshot(), before); assert.deepEqual(f.relocations(), []);
});

test('the new VM ID already belongs to another registered desktop: refused as a conflict. A row without a Host lets go', async t => {
  const f = fixture(t); second(f);
  // The other one stands there and is not read as another machine yet (its node is down).
  f.pve.vms.delete(710); f.pve.vms.set(711, { node: 'node-b', uuid: UUID, name: 'restored' }); f.pve.down.add('node-a');
  assert.equal((await f.adminSync()).relocations.find(row => row.desktopId === 'pve-710').state, 'conflict');
  assert.equal(f.row().pve_vmid, 710); assert.deepEqual(f.relocations(), []);
  // 1.3.0 (V3-1): refused for good until now, because of a row that nobody sees.
  const g = fixture(t); g.store.syncProxmox([{ vmid: 725, node: 'node-b', name: 'VM 725', status: 'running' }], g.actor); g.store.db.prepare('UPDATE desktops SET pve_available=1').run();
  g.pve.vms.delete(710); g.pve.vms.set(725, { node: 'node-b', uuid: UUID, name: 'restored' });
  assert.equal((await g.adminSync()).relocations[0].state, 'moved'); assert.equal(g.row().pve_vmid, 725);
  assert.equal(g.store.db.prepare("SELECT count(*) AS n FROM desktops WHERE id='pve-725'").get().n, 0); assert.equal(g.store.db.prepare("SELECT count(*) AS n FROM audit_events WHERE event='desktop_deleted' AND subject='pve-725'").get().n, 1);
});

test('rate limit: once per desktop a minute, and a lookup that found nothing waits longer', async t => {
  const f = fixture(t);
  f.pve.failListing('proxmox_unreachable'); f.pve.vms.get(710).node = 'node-b';
  await f.refresh(); assert.equal(f.pve.listings(), 1);
  for (let n = 0; n < 5; n++) { f.advance(5000); await f.refresh(); }
  assert.equal(f.pve.listings(), 1, 'not again within the minute');
  assert.equal(f.row().pve_node, 'node-a');
  f.advance(60000); f.pve.failListing(null); await f.refresh();
  assert.equal(f.pve.listings(), 2); assert.equal(f.row().pve_node, 'node-b');
  // Gone everywhere: a full lookup finds nothing and is not repeated every minute.
  f.pve.vms.delete(710); f.advance(5000); await f.refresh();
  assert.equal(f.pve.listings(), 2, 'the move itself was the lookup of this minute');
  f.advance(60000); await f.refresh();
  assert.equal(f.pve.listings(), 3);
  f.advance(65000); await f.refresh(); assert.equal(f.pve.listings(), 3, 'not_found waits retryMs');
  await f.adminSync(); assert.equal(f.pve.listings(), 4, 'the administrator refresh waits the minute only');
  await f.adminSync(); assert.equal(f.pve.listings(), 4);
});

test('a VM that is nowhere in Proxmox any more is told as not found, between two lookups and after an outage too, until it answers again', async t => {
  const f = fixture(t), reason = () => f.row().pve_power_error;
  // A failed read alone says the same for every VM Proxmox cannot read now; the lookup knows that there is none.
  f.pve.vms.delete(710); await f.adminSync();
  assert.equal(f.row().pve_power_status, 'unknown'); assert.equal(reason(), 'proxmox_vm_not_found');
  assert.equal(f.row().pve_available, 1, 'nothing is taken from the desktop'); assert.equal(f.store.authenticateHost(f.hostToken)?.id, f.host.hostId);
  for (let n = 0; n < 3; n++) { f.advance(5000); await f.refresh(); assert.equal(reason(), 'proxmox_vm_not_found'); }
  assert.equal(f.pve.listings(), 1, 'known without looking again');
  // Proxmox away for a moment is told as that.
  f.api.call = async () => { throw new HttpError(502, 'proxmox_unreachable'); }; f.advance(5000); await f.refresh(); assert.equal(reason(), 'proxmox_unreachable');
  f.api.call = f.pve.call; f.advance(5000); await f.refresh(); assert.equal(reason(), 'proxmox_vm_not_found'); assert.equal(f.pve.listings(), 1);
  // Its backup is restored under the same number, and later its node goes down: the VM is there, whatever the lookup before found.
  f.pve.vms.set(710, { node: 'node-a', uuid: UUID, name: 'desk' }); f.advance(5000); await f.refresh();
  assert.equal(f.row().pve_power_status, 'running'); assert.equal(reason(), null);
  f.pve.down.add('node-a'); f.advance(5000); await f.refresh(); assert.equal(reason(), 'proxmox_request_failed'); assert.equal(f.pve.listings(), 1);
});

test('each lookup that ends decides what is told: one that finds the VM again, one whose answer came too late for its refresh', async t => {
  const f = fixture(t), reason = () => f.row().pve_power_error;
  f.pve.vms.delete(710); await f.adminSync(); assert.equal(reason(), 'proxmox_vm_not_found');
  // Listed again on its node, which cannot be read.
  f.pve.vms.set(710, { node: 'node-a', uuid: UUID, name: 'desk' }); f.pve.down.add('node-a');
  f.advance(65000); await f.adminSync(); assert.equal(f.pve.listings(), 2); assert.equal(reason(), 'proxmox_request_failed');
  // A lookup that takes longer than the refresh waits is told by the next one.
  f.power.relocationWaitMs = 20; let release; f.pve.holdListing(new Promise(resolve => { release = resolve; }));
  f.pve.down.delete('node-a'); f.pve.vms.delete(710); f.advance(65000); await f.refresh(); assert.equal(reason(), 'proxmox_request_failed');
  const running = f.relocation.running.get(1); release(); await running;
  await f.refresh(); assert.equal(reason(), 'proxmox_vm_not_found'); assert.equal(f.pve.listings(), 3);
});

test('no recorded Proxmox UUID: no lookup', async t => {
  const f = fixture(t);
  f.store.db.prepare("UPDATE desktops SET pve_machine_uuid=NULL WHERE id='pve-710'").run();
  f.pve.vms.get(710).node = 'node-b';
  await f.refresh(); await f.adminSync();
  assert.equal(f.pve.listings(), 0); assert.equal(f.row().pve_node, 'node-a'); assert.deepEqual(f.relocations(), []);
});

test('a slow lookup does not hold the refresh past its wait and is picked up by the next refresh', async t => {
  const f = fixture(t);
  f.power.relocationWaitMs = 50; let release;
  f.pve.holdListing(new Promise(resolve => { release = resolve; }));
  f.pve.vms.delete(710); f.pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'restored' });
  await f.refresh();
  assert.equal(f.row().pve_power_error, 'proxmox_request_failed'); assert.equal(f.row().pve_vmid, 710);
  const running = f.relocation.running.get(1); release(); await running;
  assert.equal(f.row().pve_vmid, 725);
  await f.refresh();
  assert.equal(f.row().pve_power_status, 'running'); assert.equal(f.row().pve_power_error, null);
});

test('Console follows a moved VM before its first snapshot', async t => {
  const f = fixture(t), token = newToken();
  f.store.createSession(f.store.findUser('assigned'), tokenHash(token), Date.now(), 3600000, 'client');
  f.pve.vms.get(710).node = 'node-b';
  const relay = new Relay({ store: f.store, vault: f.vault, proxmox: f.api, publicOrigin: 'https://broker.invalid', authorizationMs: 3600000, heartbeatMs: 3600000 });
  t.after(() => relay.close());
  relay.vmRelocation = f.relocation;
  const grant = await relay.console.create(f.store.findUser('assigned'), tokenHash(token), 'pve-710');
  assert.ok(grant.id);
  const value = relay.console.grants.get(grant.id);
  assert.equal(value.node, 'node-b'); assert.equal(value.snapshot.node, 'node-b');
  assert.equal(f.row().pve_node, 'node-b');
  assert.deepEqual(f.relocations(), [{ actor: 'server', subject: 'pve-710:node-a:710:node-b:710' }]);
  relay.console.cancel(f.store.findUser('assigned'), tokenHash(token), 'pve-710', grant.id);
});

test('stream console proof follows a moved VM within its wait', async t => {
  for (const move of [pve => { pve.vms.get(710).node = 'node-b'; }, pve => { pve.vms.delete(710); pve.vms.set(725, { node: 'node-a', uuid: UUID, name: 'restored' }); }]) {
    const f = fixture(t);
    move(f.pve);
    const host = f.store.hostConsoleBinding(f.hostToken);
    const session = { id: 'session-1', userId: f.user, desktopId: 'pve-710', mode: 'stream', ws: { readyState: 1 },
      host: { tokenHash: f.hostToken, identity: { id: host.id }, capabilities: { streamProfileProtocol: streamConsoleProfileProtocol } } };
    const relay = { store: f.store, proxmox: f.api, vmRelocation: f.relocation, config: () => f.config, displayBusy: new Set(),
      current: () => true, authorized: () => true, powerBusy: () => false, consoleProofReadMs: 5000 };
    const result = await streamConsoleProof(relay, session);
    assert.deepEqual(result.proof, { protocol: streamConsoleProfileProtocol, sessionId: 'session-1', machineUuid: UUID, model: 'std' });
    assert.equal(f.relocations().length, 1);
  }
});

test('the administrator activity log names the relocation with both places', () => {
  assert.equal(eventLabel('desktop_vm_relocated'), '데스크톱 VM 위치 변경');
  const entry = auditEntry({ id: 1, created_at: 0, event: 'desktop_vm_relocated', actor: 'server', subject: 'pve-710:node-a:710:node-b:725' }, new Map(), new Map([['pve-710', {}]]));
  assert.equal(entry.desktopId, 'pve-710');
  assert.deepEqual(entry.detail, ['node-a 노드 VM 710 → node-b 노드 VM 725']);
});
