// One machine is one desktop (docs/design-multi-proxmox.md, 4, 6.3, 6.4 and 11): a local PC that Proxmox now lists as a
// VM, a VM whose Proxmox is gone, a VM that moved while its row was blocked, and what must not be taken for the same
// machine. Synthetic Store, vault and Proxmox doubles only; no network.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { HostRequests } from '../src/host-requests.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { HttpError } from '../src/errors.mjs';

const uuid = 'a1234567-89ab-4def-8123-0123456789ab', otherUuid = 'b7654321-89ab-4def-8123-0123456789ab';
const code = value => error => error instanceof HttpError && error.code === value;
const hour = 3600000;

// Proxmox as a table of VMs: vmid -> { node, uuid, name, status }. `down` is the error every read ends with.
function cluster() {
  const vms = new Map(), proxmox = { vms, down: null, scans: 0, statusReads: 0,
    at(vmid, node, expectedUuid) {
      if (proxmox.down) throw new HttpError(502, proxmox.down);
      const vm = vms.get(vmid);
      if (!vm || vm.node !== node) throw new HttpError(404, 'proxmox_vm_not_found');
      if (expectedUuid !== undefined && vm.uuid !== expectedUuid) throw new HttpError(409, 'proxmox_machine_uuid_mismatch');
      return vm;
    },
    async machineIndex() {
      proxmox.scans++; if (proxmox.down) throw new HttpError(502, proxmox.down);
      const machines = new Map();
      for (const [vmid, vm] of [...vms].sort((a, b) => a[0] - b[0])) machines.set(vm.uuid, [...machines.get(vm.uuid) ?? [], { node: vm.node, vmid, name: vm.name, status: vm.status }]);
      return { machines, total: vms.size, unread: 0 };
    },
    async machineIdentity(_config, vmid, { node, expectedUuid }) { const vm = proxmox.at(vmid, node, expectedUuid); return { machineUuid: vm.uuid, name: vm.name, pveOsType: 'win11', osFamily: 'windows', osSource: 'proxmox' }; },
    async vmStatus(_config, node, vmid) { proxmox.statusReads++; return { status: proxmox.at(vmid, node).status }; },
  };
  return proxmox;
}
function fixture(t, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), proxmox = cluster(), changed = [];
  let clock = Date.now();
  const admin = store.addUser({ name: 'kind-admin', role: 'admin', passwordHash: 'fake-no-login' });
  const user = store.addUser({ name: 'kind-user', role: 'user', passwordHash: 'fake-no-login' });
  const second = store.addUser({ name: 'kind-second', role: 'user', passwordHash: 'fake-no-login' });
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!kind', secret: 'fake-no-real-secret' }), admin);
  store.keepSetting('proxmox_initialized', '1');
  const requests = new HostRequests({ store, vault, proxmox, now: () => clock, changed: ids => changed.push(ids ?? []), ...options });
  const f = { store, vault, proxmox, requests, admin, user, second, changed, authorize: () => admin, now: () => clock, tick: ms => { clock += ms; },
    ask(machineUuid = uuid, hostname = 'WORK-PC', shown = true) {
      const input = { requestKey: newToken(), hostname, machineUuid, version: '1.1.124' };
      return { input, id: requests.create(input, 'fixture', shown).requestId };
    },
    hear: request => requests.status({ requestId: request.id, requestKey: request.input.requestKey }, 'fixture', true),
    async listed(request) { return (await requests.pendingResolved()).requests.find(row => row.requestId === request.id); },
    approve: (request, input) => requests.approve(request.id, { acknowledgeCode: true, ...input }, f.authorize),
    approvePc: (request, input = {}) => requests.approveLocalPc(request.id, { name: '회계 PC', acknowledgeCode: true, acknowledgeUnlinked: true, ...input }, f.authorize),
    rows: () => store.db.prepare('SELECT id,name,kind,description,enabled,pve_vmid,pve_node,pve_available,pve_machine_uuid,former_id FROM desktops ORDER BY id').all().map(row => ({ ...row })),
    people: id => store.db.prepare('SELECT u.username,a.clipboard_permissions AS clipboard,a.rdp_redirections AS devices,a.favorite,a.last_used_at AS used,a.group_id AS grouped,a.via_admin AS marks FROM assignments a JOIN users u ON u.id=a.user_id WHERE a.desktop_id=? ORDER BY u.username').all(id).map(row => ({ ...row })),
    host: id => store.db.prepare('SELECT id,hostname,revoked FROM hosts WHERE desktop_id=?').get(id),
    used(id, count = 2, name = '회계 PC') { for (let n = 0; n < count; n++) store.db.prepare('INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at) VALUES(?,?,?,?,?,?,?,?)').run(newToken(), user, id, name, 'stream', clock - hour, clock - hour / 2, clock - hour / 2); },
    usage: id => store.db.prepare('SELECT count(*) AS n FROM usage_connections WHERE desktop_id=?').get(id).n,
  };
  t.after(() => store.close()); return f;
}
// A local PC with everything a person and an administrator can set on it.
async function localPc(f, { hostname = 'WORK-PC', machineUuid = uuid } = {}) {
  const request = f.ask(machineUuid, hostname), { desktopId } = await f.approvePc(request), { credentials } = f.hear(request);
  settle(f, desktopId);
  return { request, desktopId, credentials };
}
function settle(f, desktopId) {
  f.store.assign('kind-user', desktopId, f.admin); f.store.assign('kind-second', desktopId, f.admin);
  f.store.updateAssignmentPolicy('kind-user', desktopId, { clipboardPolicy: { textToRemote: true, textToLocal: true, filesToRemote: false, filesToLocal: false }, devicePolicy: { drives: true, printers: true, usbDevices: false, smartCards: false, serialPorts: false } }, f.admin);
  f.store.setFavorite(f.user, desktopId, true); f.store.markUsed(f.user, desktopId, f.now() - hour);
  const group = f.store.desktopGroups(f.user)[0]?.id ?? f.store.replaceDesktopGroups(f.user, [{ name: '업무' }]).find(row => row.name === '업무')?.id ?? f.store.desktopGroups(f.user)[0].id;
  f.store.setDesktopGroup(f.user, desktopId, group);
  f.store.setFavorite(f.admin, desktopId, true);
  f.used(desktopId);
}
// A VM desktop registered through its request, as the console does it.
async function registeredVm(f, vmid = 710, { machineUuid = uuid, name = '설계 VM', node = 'pve-a', hostname = 'WORK-PC' } = {}) {
  f.proxmox.vms.set(vmid, { node, uuid: machineUuid, name, status: 'running' });
  const request = f.ask(machineUuid, hostname); f.tick(1000); await f.listed(request);
  const { desktopId } = await f.approve(request, { node, vmid, serverMatch: true }), { credentials } = f.hear(request);
  settle(f, desktopId); f.tick(hour); // The request is done and the cluster read is old.
  return { request, desktopId, credentials };
}
const without = (people, ...keys) => people.map(row => Object.fromEntries(Object.entries(row).filter(([key]) => !keys.includes(key))));

// --- item 1 (R7) ---------------------------------------------------------------------------------------------------
test('a local PC that Proxmox now lists as a VM: the request names it, and one approval turns it into the VM with everything kept', async t => {
  const f = fixture(t), pc = await localPc(f);
  f.store.updateDesktop(pc.desktopId, { description: '3층 회계팀' }, f.admin);
  const before = f.people(pc.desktopId); assert.equal(before.length, 3);
  f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACCOUNTING', status: 'running' }); f.tick(hour);
  const again = f.ask(); f.tick(1000);
  const listed = await f.listed(again);
  assert.equal(listed.vmLookup.state, 'matched'); assert.equal(listed.vmLookup.vm.vmid, 300);
  assert.deepEqual([listed.sameMachine?.desktopId, listed.sameMachine?.name, listed.sameMachine?.kind], [pc.desktopId, '회계 PC', 'pc']);
  assert.equal(listed.localPcRegistration.allowed, false);
  const result = await f.approve(again, { node: 'pve-a', vmid: 300, serverMatch: true, sameDesktopId: pc.desktopId, replaceExisting: true });
  assert.equal(result.desktopId, 'pve-300');
  assert.deepEqual(f.rows(), [{ id: 'pve-300', name: '회계 PC', kind: 'vm', description: '3층 회계팀', enabled: 1, pve_vmid: 300, pve_node: 'pve-a', pve_available: 1, pve_machine_uuid: uuid, former_id: pc.desktopId }]);
  assert.deepEqual(f.people('pve-300'), before);
  assert.equal(f.usage('pve-300'), 2); assert.equal(f.usage(pc.desktopId), 0);
  // The new Host is the one that counts; the old one's token is dead.
  const { credentials } = f.hear(again); assert.equal(credentials.desktopId, 'pve-300');
  assert.equal(f.store.authenticateHost(tokenHash(credentials.hostToken)).desktop_id, 'pve-300');
  assert.equal(f.store.authenticateHost(tokenHash(pc.credentials.hostToken)), undefined);
  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM local_pc_approvals').get().n, 0);
  assert.equal(f.store.listDesktops(f.user)[0].id, 'pve-300');
  assert.deepEqual(f.changed.at(-1), [pc.desktopId]);
  // The Host asks twice, or a second administrator presses too: the same answer, not a second change.
  assert.equal((await f.approve(again, { node: 'pve-a', vmid: 300, serverMatch: true, sameDesktopId: pc.desktopId, replaceExisting: true })).desktopId, 'pve-300');
});
test('an approval that does not name the local PC makes no second desktop', async t => {
  const f = fixture(t), pc = await localPc(f);
  f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACCOUNTING', status: 'running' }); f.tick(hour);
  const again = f.ask(); f.tick(1000); await f.listed(again);
  for (const input of [{ serverMatch: true }, {}, { serverMatch: true, sameDesktopId: 'pc-00000000-0000-4000-8000-000000000000' }]) {
    await assert.rejects(f.approve(again, { node: 'pve-a', vmid: 300, ...input }), code('host_request_same_desktop_required'));
  }
  assert.deepEqual(f.rows().map(row => row.id), [pc.desktopId]); assert.equal(f.host(pc.desktopId).id, pc.credentials.hostId);
  // Named, but the Host is not to be replaced.
  await assert.rejects(f.approve(again, { node: 'pve-a', vmid: 300, serverMatch: true, sameDesktopId: pc.desktopId }), code('host_already_registered'));
});
test('the local PC takes the place of a VM row without a Host under that number, whichever machine that row was', async t => {
  for (const [rowUuid, id] of [[uuid, 'pve-300'], [null, 'pve-300'], [otherUuid, 'pve-10000000300']]) {
    const f = fixture(t), pc = await localPc(f);
    f.store.addDesktop({ id: 'pve-300', name: 'VM 300', vmid: 300, description: 'Proxmox VM 300' }, f.admin);
    f.store.db.prepare("UPDATE desktops SET pve_node='pve-a',pve_machine_uuid=?,pve_machine_checked_at=1 WHERE id='pve-300'").run(rowUuid);
    f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACCOUNTING', status: 'running' }); f.tick(hour);
    const again = f.ask(); f.tick(1000); await f.listed(again);
    assert.equal((await f.approve(again, { node: 'pve-a', vmid: 300, sameDesktopId: pc.desktopId, replaceExisting: true })).desktopId, id);
    const rows = f.rows(); assert.equal(rows.length, 1);
    assert.deepEqual([rows[0].id, rows[0].name, rows[0].description, rows[0].former_id, rows[0].pve_machine_uuid], [id, '회계 PC', 'Proxmox VM 300', pc.desktopId, uuid]);
    assert.equal(f.people(id).length, 3);
  }
});
test('a machine that already stands twice, as a local PC and as a VM, is one desktop after the next approval', async t => {
  const f = fixture(t), pc = await localPc(f);
  // What released servers did: a second desktop for the VM, with the same machine and its own people.
  f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACCOUNTING', status: 'running' });
  f.store.addDesktop({ id: 'pve-300', name: 'ACCOUNTING', vmid: 300, description: 'Proxmox VM 300' }, f.admin);
  f.store.db.prepare("UPDATE desktops SET pve_node='pve-a',pve_machine_uuid=?,pve_machine_checked_at=1 WHERE id='pve-300'").run(uuid);
  f.store.db.prepare("INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES('twice','pve-300','twice','WORK-PC',?,'1.1.124',1)").run(uuid);
  f.store.assign('kind-second', 'pve-300', f.admin); f.used('pve-300', 1);
  f.store.updateAssignmentPolicy('kind-second', 'pve-300', { clipboardPolicy: { textToRemote: true, textToLocal: false, filesToRemote: false, filesToLocal: false } }, f.admin);
  const own = f.people('pve-300')[0];
  f.tick(hour); const again = f.ask(); f.tick(1000);
  const listed = await f.listed(again); assert.equal(listed.sameMachine.desktopId, pc.desktopId);
  await assert.rejects(f.approve(again, { desktopId: 'pve-300', replaceExisting: true }), code('host_request_same_desktop_required'));
  await f.approve(again, { desktopId: 'pve-300', replaceExisting: true, sameDesktopId: pc.desktopId });
  const rows = f.rows(); assert.deepEqual(rows.map(row => [row.id, row.name, row.former_id]), [['pve-300', 'ACCOUNTING', pc.desktopId]]);
  // Nobody lost a desktop. Who was on both keeps what the VM gave, with the marks of both.
  assert.deepEqual(f.people('pve-300').map(row => [row.username, row.marks]), [['kind-admin', 1], ['kind-second', 0], ['kind-user', 0]]);
  assert.equal(f.people('pve-300').find(row => row.username === 'kind-second').clipboard, own.clipboard);
  assert.equal(f.usage('pve-300'), 3);
});

// --- item 12 --------------------------------------------------------------------------------------------------------
test('a blocked VM whose Host is installed anew under another number is that desktop, not a second one', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710), before = f.people(vm.desktopId);
  // 710 was given to another VM; the real one is 900 on another node. The row is blocked.
  f.proxmox.vms.set(710, { node: 'pve-a', uuid: otherUuid, name: 'NEWCOMER', status: 'running' });
  f.proxmox.vms.set(900, { node: 'pve-b', uuid, name: 'DESIGN', status: 'running' });
  f.store.db.prepare("UPDATE desktops SET pve_available=0,pve_power_error='proxmox_machine_uuid_mismatch',pve_power_status='unknown' WHERE id=?").run(vm.desktopId);
  f.store.keepSetting('vm_late_start', JSON.stringify({ [vm.desktopId]: { task: 'x', since: 1 }, 'pve-1': { task: 'y', since: 2 } }));
  f.store.keepSetting('vm_away', JSON.stringify({ [vm.desktopId]: 1 }));
  const again = f.ask(); f.tick(1000);
  const listed = await f.listed(again);
  assert.deepEqual([listed.vmLookup.state, listed.vmLookup.vm.desktopId, listed.vmLookup.vm.hasExistingHost], ['matched', vm.desktopId, true]);
  assert.deepEqual([listed.sameMachine.desktopId, listed.sameMachine.vmid, listed.sameMachine.node], [vm.desktopId, 710, 'pve-a']);
  await assert.rejects(f.approve(again, { node: 'pve-b', vmid: 900, serverMatch: true }), code('host_request_same_desktop_required'));
  assert.equal((await f.approve(again, { node: 'pve-b', vmid: 900, serverMatch: true, replaceExisting: true, sameDesktopId: vm.desktopId })).desktopId, vm.desktopId);
  assert.deepEqual(f.rows().map(row => [row.id, row.pve_vmid, row.pve_node, row.pve_available, row.name, row.description]), [[vm.desktopId, 900, 'pve-b', 1, '설계 VM', 'Proxmox VM 900']]);
  assert.deepEqual(f.people(vm.desktopId), before); assert.equal(f.usage(vm.desktopId), 2);
  // A start meant for the old place must not reach the new one.
  assert.deepEqual(JSON.parse(f.store.setting('vm_late_start')), { 'pve-1': { task: 'y', since: 2 } }); assert.deepEqual(JSON.parse(f.store.setting('vm_away')), {});
  assert.deepEqual(f.changed.at(-1), [vm.desktopId]);
});
test('two VMs that changed numbers: approving one leaves the other its people', async t => {
  const f = fixture(t), a = await registeredVm(f, 100, { name: 'A' }), b = await registeredVm(f, 101, { machineUuid: otherUuid, name: 'B', hostname: 'OTHER' });
  f.proxmox.vms.set(101, { node: 'pve-a', uuid, name: 'A', status: 'running' }); f.proxmox.vms.set(100, { node: 'pve-a', uuid: otherUuid, name: 'B', status: 'running' });
  f.store.db.prepare("UPDATE desktops SET pve_available=0,pve_power_error='proxmox_machine_uuid_mismatch'").run();
  const again = f.ask(); f.tick(1000); await f.listed(again);
  await f.approve(again, { node: 'pve-a', vmid: 101, serverMatch: true, replaceExisting: true, sameDesktopId: a.desktopId });
  assert.deepEqual(f.rows().map(row => [row.id, row.pve_vmid, row.pve_available]), [[a.desktopId, 101, 1], [b.desktopId, 100, 0]]);
  assert.equal(f.people(a.desktopId).length, 3); assert.equal(f.people(b.desktopId).length, 3); assert.equal(f.host(b.desktopId).revoked, 0);
});

test('a local PC does not push another registered desktop off its VM number', async t => {
  const f = fixture(t), other = await registeredVm(f, 300, { machineUuid: otherUuid, name: 'OTHER', hostname: 'OTHER' }), pc = await localPc(f);
  f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'WORK', status: 'running' }); f.tick(hour);
  const again = f.ask(); f.tick(1000); const listed = await f.listed(again); assert.deepEqual([listed.vmLookup.vm.replacesName, listed.sameMachine.desktopId], [f.store.desktopName(other.desktopId), pc.desktopId]);
  const before = f.rows(); await assert.rejects(f.approve(again, { node: 'pve-a', vmid: 300, serverMatch: true, replaceExisting: true, sameDesktopId: pc.desktopId }), code('host_vm_number_in_use'));
  assert.deepEqual(f.rows(), before); assert.equal(f.people(other.desktopId).length, 3); assert.equal(f.people(pc.desktopId).length, 3);
});

// --- item 7 ---------------------------------------------------------------------------------------------------------
test('another machine under a deleted number is its own desktop: its own name, an id that was never used, nothing of the old one', async t => {
  const f = fixture(t), old = await registeredVm(f, 174, { name: 'OLD-VM' });
  f.store.updateDesktop(old.desktopId, { name: '김 대리 PC', description: '4층' }, f.admin);
  f.proxmox.vms.set(174, { node: 'pve-a', uuid: otherUuid, name: 'NEW-VM', status: 'running' });
  for (const replace of [false, true]) {
    const again = f.ask(otherUuid, 'NEW-WINDOWS'); f.tick(1000); await f.listed(again);
    if (!replace) { await assert.rejects(f.approve(again, { node: 'pve-a', vmid: 174, serverMatch: true }), code('host_already_registered')); f.requests.reject(again.id, f.authorize); continue; }
    const { desktopId } = await f.approve(again, { node: 'pve-a', vmid: 174, serverMatch: true, replaceExisting: true });
    assert.deepEqual(f.rows().map(row => [row.id, row.name, row.description, row.former_id, row.pve_machine_uuid]), [[desktopId, 'NEW-VM', 'Proxmox VM 174', null, otherUuid]]);
    assert.notEqual(desktopId, old.desktopId); assert.deepEqual(f.people(desktopId), []);
    assert.equal(f.usage(desktopId), 0); assert.equal(f.usage(old.desktopId), 2);
  }
});
test('a VM number typed by hand gives the desktop the name Proxmox has', async t => {
  const f = fixture(t); f.proxmox.vms.set(174, { node: 'pve-a', uuid, name: 'NEW-VM', status: 'running' });
  const request = f.ask(); await f.approve(request, { node: 'pve-a', vmid: 174 });
  assert.deepEqual(f.rows().map(row => [row.id, row.name]), [['pve-174', 'NEW-VM']]);
});

// --- item 8 (R9) ----------------------------------------------------------------------------------------------------
test('two different PCs with the same junk UUID: the second does not get the first one’s desktop', async t => {
  const online = new Set(), f = fixture(t, { hostOnline: id => online.has(id) }), first = await localPc(f, { hostname: 'FRONT-DESK' });
  online.add(first.desktopId); f.tick(hour);
  const other = f.ask(uuid, 'WAREHOUSE'), before = f.rows(), people = f.people(first.desktopId);
  const listed = await f.listed(other);
  assert.deepEqual([listed.sameMachine.desktopId, listed.sameMachine.hostname, listed.sameMachine.online, listed.sameMachine.another], [first.desktopId, 'FRONT-DESK', true, true]);
  assert.deepEqual([listed.localPcRegistration.allowed, listed.localPcRegistration.reason], [false, 'local_pc_uuid_shared']);
  // Both are on at once under two Windows names: whatever the administrator ticks, this is another PC.
  await assert.rejects(f.approvePc(other, { desktopId: first.desktopId, replaceExisting: true }), code('local_pc_uuid_shared'));
  await assert.rejects(f.approvePc(other), code('local_pc_uuid_shared'));
  assert.deepEqual(f.rows(), before); assert.deepEqual(f.people(first.desktopId), people); assert.equal(f.host(first.desktopId).id, first.credentials.hostId);
  // The first PC is off: only the administrator can know. A new name does not say it is another PC (Windows was installed anew).
  online.clear();
  assert.equal((await f.listed(other)).localPcRegistration.allowed, true);
  await assert.rejects(f.approvePc(other), code('local_pc_already_registered'));
  assert.equal((await f.approvePc(other, { desktopId: first.desktopId, replaceExisting: true })).desktopId, first.desktopId);
});
test('a VM that carries the UUID of a local PC that is on right now is not that PC', async t => {
  const online = new Set(), f = fixture(t, { hostOnline: id => online.has(id) }), pc = await localPc(f, { hostname: 'FRONT-DESK' });
  online.add(pc.desktopId); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'COPY', status: 'running' }); f.tick(hour);
  const copy = f.ask(uuid, 'COPY'); f.tick(1000); await f.listed(copy);
  await assert.rejects(f.approve(copy, { node: 'pve-a', vmid: 300, serverMatch: true, replaceExisting: true, sameDesktopId: pc.desktopId }), code('local_pc_uuid_shared'));
  assert.deepEqual(f.rows().map(row => row.id), [pc.desktopId]);
});

// --- item 11 (R7-2) -------------------------------------------------------------------------------------------------
for (const [name, gone] of [
  ['cannot be read', f => { f.proxmox.down = 'proxmox_unreachable'; f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_unreachable',pve_power_status='unknown'").run(); }],
  ['no longer has the VM', f => { f.proxmox.vms.clear(); f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_vm_not_found',pve_power_status='unknown'").run(); }],
  ['gave its number to another VM', f => { f.proxmox.vms.set(710, { node: 'pve-a', uuid: otherUuid, name: 'NEWCOMER', status: 'running' }); f.store.db.prepare("UPDATE desktops SET pve_available=0,pve_power_error='proxmox_machine_uuid_mismatch'").run(); }],
]) test(`a registered VM whose Proxmox ${name} can go on as a local PC, with its people`, async t => {
  const f = fixture(t), vm = await registeredVm(f, 710), before = f.people(vm.desktopId);
  gone(f); const again = f.ask(); f.tick(1000);
  const listed = await f.listed(again), { allowed, existingDesktopId, existingName, existingKind } = listed.localPcRegistration;
  assert.deepEqual([allowed, existingDesktopId, existingName, existingKind], [true, vm.desktopId, '설계 VM', 'vm']);
  await assert.rejects(f.approvePc(again), code('host_request_same_desktop_required'));
  const result = await f.approvePc(again, { name: '설계 VM', desktopId: vm.desktopId, replaceExisting: true });
  assert.equal(result.desktopId, `pc-${again.id}`);
  assert.deepEqual(f.rows(), [{ id: result.desktopId, name: '설계 VM', kind: 'pc', description: '관리자가 승인한 로컬 PC', enabled: 1, pve_vmid: null, pve_node: null, pve_available: 1, pve_machine_uuid: null, former_id: vm.desktopId }]);
  assert.deepEqual(f.people(result.desktopId), before); assert.equal(f.usage(result.desktopId), 2);
  const { credentials } = f.hear(again); assert.equal(f.store.authenticateHost(tokenHash(credentials.hostToken)).desktop_id, result.desktopId);
  assert.equal(f.store.authenticateHost(tokenHash(vm.credentials.hostToken)), undefined);
  assert.equal(f.store.listDesktops(f.user)[0].id, result.desktopId); assert.deepEqual(f.changed.at(-1), [vm.desktopId]);
  assert.equal((await f.approvePc(again, { name: '설계 VM', desktopId: vm.desktopId, replaceExisting: true })).desktopId, result.desktopId);
  // Its Proxmox came back: the same machine is a VM again, still one desktop, and no old id is used twice.
  f.proxmox.down = null; f.proxmox.vms.set(710, { node: 'pve-a', uuid, name: 'DESIGN', status: 'running' }); f.tick(hour);
  const back = f.ask(); f.tick(1000); await f.listed(back);
  const { desktopId } = await f.approve(back, { node: 'pve-a', vmid: 710, serverMatch: true, replaceExisting: true, sameDesktopId: result.desktopId });
  assert.deepEqual(f.rows().map(row => [row.id, row.name, row.description, row.former_id]), [['pve-10000000710', '설계 VM', 'Proxmox VM 710', result.desktopId]]);
  assert.deepEqual(f.people(desktopId), before); assert.equal(f.usage(desktopId), 2);
});
test('a VM whose Host was removed blocks nothing once its Proxmox is gone', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710);
  f.store.removeHostRegistration(vm.desktopId, vm.credentials.hostId, f.admin, () => {}); f.proxmox.down = 'proxmox_unreachable';
  const again = f.ask(); f.tick(1000); const listed = await f.listed(again);
  assert.deepEqual([listed.localPcRegistration.allowed, listed.localPcRegistration.existingDesktopId], [true, vm.desktopId]);
  const { desktopId } = await f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true });
  assert.deepEqual(f.rows().map(row => [row.id, row.name]), [[desktopId, '회계 PC']]); assert.deepEqual(f.people(desktopId), []);
});
test('a VM that Proxmox still runs does not become a local PC, also when the answer changed since the list was shown', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710);
  const again = f.ask(); f.tick(1000);
  assert.equal((await f.listed(again)).localPcRegistration.allowed, false);
  await assert.rejects(f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true }), code('host_request_matches_vm'));
  f.proxmox.down = 'proxmox_unreachable'; f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_unreachable'").run(); f.tick(1000);
  assert.equal((await f.listed(again)).localPcRegistration.allowed, true);
  f.proxmox.down = null;
  await assert.rejects(f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true }), code('host_request_matches_vm'));
  assert.deepEqual(f.rows().map(row => row.id), [vm.desktopId]);
});

test('a VM that changed while Proxmox was asked does not become a local PC', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710);
  f.proxmox.down = 'proxmox_unreachable'; f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_unreachable'").run();
  const again = f.ask(); f.tick(1000); await f.listed(again);
  f.proxmox.machineIdentity = async () => { f.store.db.prepare('UPDATE desktops SET pve_vmid=711 WHERE id=?').run(vm.desktopId); throw new HttpError(502, 'proxmox_unreachable'); };
  await assert.rejects(f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true }), code('local_pc_registration_changed'));
  assert.deepEqual(f.rows().map(row => [row.id, row.pve_vmid]), [[vm.desktopId, 711]]); assert.equal(f.people(vm.desktopId).length, 3);
});

// --- what the administrator is told before it -----------------------------------------------------------------------
// The VM row of this machine, whose Host was deleted: available, its identity checked.
function hostlessVm(f, vmid = 300) {
  f.store.addDesktop({ id: `pve-${vmid}`, name: `VM ${vmid}`, vmid, description: `Proxmox VM ${vmid}` }, f.admin);
  f.store.db.prepare("UPDATE desktops SET pve_node='pve-a',pve_available=1,pve_machine_uuid=?,pve_machine_checked_at=1 WHERE pve_vmid=?").run(uuid, vmid); f.tick(hour);
}
test('a local PC with a Host beside its VM row without one: the request says that a Host is replaced', async t => {
  const f = fixture(t), pc = await localPc(f); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACC', status: 'running' }); hostlessVm(f);
  const again = f.ask(); f.tick(1000); const [row] = (await f.listed(again)).candidates;
  assert.deepEqual(row, { desktopId: 'pve-300', connection: 1, connectionName: null, vmid: 300, name: 'VM 300', node: 'pve-a', hasExistingHost: true, hostname: 'WORK-PC', online: false });
  const input = { desktopId: 'pve-300', sameDesktopId: pc.desktopId }; await assert.rejects(f.approve(again, { ...input, replaceExisting: false }), code('host_already_registered'));
  assert.equal((await f.approve(again, { ...input, replaceExisting: true })).desktopId, 'pve-300'); assert.deepEqual(f.rows().map(value => [value.id, value.name]), [['pve-300', '회계 PC']]); assert.equal(f.people('pve-300').length, 3);
});
test('a PC renamed since its registration can be approved once its old channel is closed, with the request it made', async t => {
  const online = new Set(), f = fixture(t, { hostOnline: id => online.has(id) }), pc = await localPc(f); online.add(pc.desktopId); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACC', status: 'running' }); f.tick(hour);
  const again = f.ask(uuid, 'NEW-NAME'), input = { node: 'pve-a', vmid: 300, serverMatch: true, sameDesktopId: pc.desktopId, replaceExisting: true }; f.tick(1000); assert.equal((await f.listed(again)).sameMachine.another, true);
  await assert.rejects(f.approve(again, input), code('local_pc_uuid_shared'));
  online.clear(); f.tick(60000); assert.equal((await f.listed(again)).sameMachine.another, false); assert.equal((await f.approve(again, input)).desktopId, 'pve-300'); assert.equal(f.people('pve-300').length, 3);
});
test('a VM number typed by hand does not delete the other desktop registered there', async t => {
  const f = fixture(t), other = await registeredVm(f, 300, { machineUuid: otherUuid, name: 'OTHER', hostname: 'OTHER' }); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'NEWCOMER', status: 'running' }); f.proxmox.machineIndex = async () => ({ machines: new Map(), total: 2, unread: 1 }); f.tick(hour);
  const again = f.ask(uuid, 'NEWCOMER'); f.tick(1000); await f.listed(again); const before = f.rows();
  for (const replaceExisting of [false, true]) await assert.rejects(f.approve(again, { node: 'pve-a', vmid: 300, replaceExisting }), code('host_vm_number_in_use'));
  assert.deepEqual(f.rows(), before); assert.equal(f.people(other.desktopId).length, 3); assert.ok(f.store.authenticateHost(tokenHash(other.credentials.hostToken)));
  // Once its Host is deleted, as the refusal says, nobody loses anything and the number is free.
  f.store.removeHostRegistration(other.desktopId, other.credentials.hostId, f.admin, () => {}); const { desktopId } = await f.approve(again, { node: 'pve-a', vmid: 300, replaceExisting: true }); assert.deepEqual(f.rows().map(row => [row.id, row.name]), [[desktopId, 'NEWCOMER']]);
});
test('a clone that asks: the request tells which Host is connected and would be replaced', async t => {
  const online = new Set(), f = fixture(t, { hostOnline: id => online.has(id) }), vm = await registeredVm(f, 710); online.add(vm.desktopId); f.proxmox.vms.set(901, { node: 'pve-a', uuid, name: 'CLONE', status: 'running' });
  f.store.db.prepare("UPDATE desktops SET pve_power_status='running',pve_power_error=NULL").run();
  const clone = f.ask(uuid, 'CLONE-PC'); f.tick(1000); let [row] = (await f.listed(clone)).candidates; assert.deepEqual([row.vmid, row.hasExistingHost, row.hostname, row.online], [710, true, 'WORK-PC', true]);
  online.clear(); [row] = (await f.listed(clone)).candidates; assert.equal(row.online, false);
  // The same for a VM that only Proxmox places: another machine is registered under its number.
  const g = fixture(t, { hostOnline: () => true }); await registeredVm(g, 174, { machineUuid: otherUuid, hostname: 'OLD-WINDOWS' }); g.proxmox.vms.set(174, { node: 'pve-a', uuid, name: 'NEW', status: 'running' });
  const again = g.ask(); g.tick(1000); const found = (await g.listed(again)).vmLookup.vm; assert.deepEqual([found.hostname, found.online, typeof found.replacesName], ['OLD-WINDOWS', true, 'string']);
});
test('a local PC that takes over the VM rows of the same machine names them first', async t => {
  const f = fixture(t), pc = await localPc(f); hostlessVm(f); f.store.assign('kind-user', 'pve-300', f.admin); f.proxmox.down = 'proxmox_unreachable';
  const again = f.ask(); f.tick(1000); const { localPcRegistration: registration } = await f.listed(again);
  assert.deepEqual([registration.allowed, registration.existingDesktopId, registration.joins], [true, pc.desktopId, ['VM 300']]);
  await f.approvePc(again, { desktopId: pc.desktopId, replaceExisting: true }); assert.deepEqual(f.rows().map(row => row.id), [pc.desktopId]);
  const g = fixture(t); await localPc(g); g.proxmox.down = 'proxmox_unreachable'; const alone = g.ask(); g.tick(1000); assert.equal(Object.hasOwn((await g.listed(alone)).localPcRegistration, 'joins'), false);
});

// --- R1 -------------------------------------------------------------------------------------------------------------
test('a VM that is off while the Host that asks is alive is a copy: not offered, not approved, and the machine can be a local PC', async t => {
  const f = fixture(t); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'OLD-COPY', status: 'stopped' });
  const request = f.ask(); f.tick(3000); f.hear(request); f.tick(3000);
  // The cluster was read after the Host was last heard: the machine may have gone off in between.
  assert.equal((await f.listed(request)).vmLookup.state, 'searching'); f.tick(1000); f.hear(request);
  const listed = await f.listed(request);
  assert.deepEqual([listed.vmLookup.state, listed.vmLookup.vm], ['copy', { connection: 1, connectionName: null, node: 'pve-a', vmid: 300, name: 'OLD-COPY' }]);
  assert.equal(listed.localPcRegistration.allowed, true); f.hear(request);
  await assert.rejects(f.approve(request, { node: 'pve-a', vmid: 300, serverMatch: true }), code('host_request_match_changed'));
  await assert.rejects(f.approve(request, { node: 'pve-a', vmid: 300 }), code('host_request_vm_stopped'));
  assert.deepEqual(f.rows(), []);
  assert.match((await f.approvePc(request)).desktopId, /^pc-/);
});
test('a VM that started after the cluster was read, or whose Host has gone quiet, is not called a copy', async t => {
  const f = fixture(t); f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'DESIGN', status: 'stopped' });
  const early = f.ask(otherUuid); f.tick(1000); await f.listed(early); // the read, with 300 off
  f.tick(5000); f.proxmox.vms.get(300).status = 'running'; const request = f.ask();
  assert.equal((await f.listed(request)).vmLookup.state, 'searching');
  for (let n = 0; n < 5; n++) { f.tick(4000); f.hear(request); }
  assert.equal((await f.listed(request)).vmLookup.state, 'matched');
  // Shut down after it asked: the machine is simply off.
  f.proxmox.vms.get(300).status = 'stopped'; f.tick(90000);
  assert.equal((await f.listed(request)).vmLookup.state, 'matched');
  assert.equal((await f.approve(request, { node: 'pve-a', vmid: 300, serverMatch: true })).desktopId, 'pve-300');
});
test('a registered VM that is off while its machine asks as a real PC: the desktop can follow the machine', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710);
  f.proxmox.vms.get(710).status = 'stopped'; f.store.db.prepare("UPDATE desktops SET pve_power_status='stopped'").run();
  const again = f.ask(); f.tick(2000); f.hear(again); const listed = await f.listed(again);
  assert.equal(listed.vmLookup.state, 'copy'); assert.deepEqual([listed.localPcRegistration.allowed, listed.localPcRegistration.existingDesktopId], [true, vm.desktopId]);
  await assert.rejects(f.approve(again, { desktopId: vm.desktopId, replaceExisting: true }), code('host_request_vm_stopped'));
  assert.equal((await f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true })).desktopId, `pc-${again.id}`);
});

// --- ids ------------------------------------------------------------------------------------------------------------
test('an id that was used once is not given again', async t => {
  const f = fixture(t), vm = await registeredVm(f, 710);
  f.proxmox.down = 'proxmox_unreachable'; f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_unreachable'").run();
  const again = f.ask(); f.tick(1000); await f.listed(again);
  const { desktopId } = await f.approvePc(again, { desktopId: vm.desktopId, replaceExisting: true });
  // The local PC goes too, and with it the only row that named the old id.
  f.store.removeHostRegistration(desktopId, f.hear(again).credentials.hostId, f.admin, () => {}); assert.deepEqual(f.rows(), []);
  f.proxmox.down = null; f.proxmox.vms.set(710, { node: 'pve-a', uuid: otherUuid, name: 'NEWCOMER', status: 'running' }); f.tick(hour);
  const next = f.ask(otherUuid); f.tick(1000); await f.listed(next);
  assert.equal((await f.approve(next, { node: 'pve-a', vmid: 710, serverMatch: true })).desktopId, 'pve-10000000710');
  // A record of two years ago is enough.
  f.used('pve-800', 1); f.proxmox.vms.set(800, { node: 'pve-a', uuid, name: 'X', status: 'running' });
  const third = f.ask(); await f.approve(third, { node: 'pve-a', vmid: 800 });
  assert.equal(f.rows().find(row => row.pve_vmid === 800).id, 'pve-10000000800');
});
test('the apps are told the id a desktop had before, and another machine or a removed Host forgets it', async t => {
  const f = fixture(t), pc = await localPc(f);
  assert.equal(Object.hasOwn(f.store.listDesktops(f.user)[0], 'formerId'), false);
  f.proxmox.vms.set(300, { node: 'pve-a', uuid, name: 'ACCOUNTING', status: 'running' }); f.tick(hour);
  const again = f.ask(); await f.approve(again, { node: 'pve-a', vmid: 300, sameDesktopId: pc.desktopId, replaceExisting: true });
  const listed = f.store.listDesktops(f.user)[0]; assert.equal(listed.formerId, pc.desktopId); assert.equal(Object.hasOwn(listed, 'former_id'), false);
  const changed = f.store.db.prepare("SELECT actor,subject FROM audit_events WHERE event='desktop_kind_changed'").all();
  assert.deepEqual(changed.map(row => ({ ...row })), [{ actor: f.admin, subject: `${pc.desktopId}:pve-300` }]);
  f.store.removeHostRegistration('pve-300', f.hear(again).credentials.hostId, f.admin, () => {});
  assert.equal(f.rows()[0].former_id, null);
  f.store.db.prepare("UPDATE desktops SET former_id='pc-old'").run();
  f.store.bindMachineIdentity('pve-300', otherUuid, f.admin); assert.equal(f.rows()[0].former_id, null);
});
