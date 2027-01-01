// Which machine asks, over several Proxmox servers (docs/design-multi-proxmox.md chapter 4: R1 to R14, and V5 and V7 of
// chapter 5). Real HTTPS fakes with the same node name and the same VM IDs (helpers/several-proxmox.mjs).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { dump, machines, machineUuid, people, somePc } from './helpers/machines.mjs';

// Another machine than every VM of the fakes, as VM `vmid` of Proxmox k.
const put = (f, k, vmid, more = {}) => { f.fakes[k - 1].vms.set(vmid, { node: 'pve', name: `NEW-${k}`, uuid: somePc, status: 'running', tags: '', agent: '1', vga: 'std', uptime: 9, diskwrite: 1, ...more }); };
const off = (f, ...ns) => f.store.keepSetting('proxmox_connections', JSON.stringify({ next: 9, items: Object.fromEntries([1, 2, 3].map(n => [n, { name: ['본사', '지점', '연구소'][n - 1], ...(ns.includes(n) ? { off: true } : {}) }])) }));

test('R1: in one of them: the answer names it, and approval goes to that one only', async t => {
  const f = await machines(t, { hosts: true }); put(f, 2, 300); put(f, 1, 300, { uuid: machineUuid(1, 300) }); const request = f.ask(), listed = await f.listed(request);
  assert.deepEqual(listed.vmLookup, { state: 'matched', unread: [], vm: { connection: 2, connectionName: '지점', node: 'pve', vmid: 300, name: 'NEW-2', desktopId: null, hasExistingHost: false } });
  // The same place in the other one is another machine, whoever says it was found there.
  await f.refused(() => f.approve(request, { connection: 1, node: 'pve', vmid: 300, serverMatch: true }), 'host_request_match_changed');
  await f.refused(() => f.approve(request, { connection: 1, node: 'pve', vmid: 300 }), 'proxmox_machine_uuid_mismatch');
  f.fakes[0].forget(); const input = { connection: 2, node: 'pve', vmid: 300, serverMatch: true }, { desktopId } = await f.approve(request, input);
  assert.deepEqual([desktopId, f.row(desktopId).pve_conn, f.row(desktopId).pve_vmid, f.row(desktopId).pve_machine_uuid], ['pve-300', 2, 300, somePc]); assert.equal(f.fakes[0].requests.length, 0);
  // Pressed twice: the same answer; for the other Proxmox it is no repetition.
  assert.equal((await f.approve(request, input)).desktopId, desktopId); await f.refused(() => f.approve(request, { ...input, serverMatch: undefined, connection: 1 }), 'host_request_conflict');
  // The same number there gets the next free id.
  const next = f.ask(machineUuid(1, 300), 'NEXT'); assert.equal((await f.listed(next)).vmLookup.vm.connection, 1); assert.equal((await f.approve(next, { connection: 1, node: 'pve', vmid: 300, serverMatch: true })).desktopId, 'pve-10000000300');
});

test('R12: which Proxmox has to be said when there are several, never the first one; an old page with one connection needs not', async t => {
  const f = await machines(t, { hosts: true }); put(f, 1, 300); put(f, 2, 300, { uuid: machineUuid(2, 300) }); const request = f.ask(); await f.listed(request); f.fakes.forEach(fake => fake.forget());
  for (const more of [{}, { serverMatch: true }]) await f.refused(() => f.approve(request, { node: 'pve', vmid: 300, ...more }), 'proxmox_connection_required');
  off(f, 2); await f.refused(() => f.approve(request, { node: 'pve', vmid: 300 }), 'proxmox_connection_required'); off(f);
  for (const connection of [0, '1', 1.5, null]) await f.refused(() => f.approve(request, { connection, node: 'pve', vmid: 300 }), 'invalid_host_approval');
  await f.refused(() => f.approve(request, { connection: 9, node: 'pve', vmid: 300 }), 'proxmox_not_configured'); assert.equal(f.fakes.reduce((sum, fake) => sum + fake.requests.length, 0), 0);
  // A desktop that is known has its connection.
  const known = f.ask(machineUuid(2, 101), 'KNOWN'), row = await f.listed(known); assert.deepEqual(row.candidates.map(value => [value.desktopId, value.connection, value.connectionName, value.vmid]), [[f.ids(2, 101), 2, '지점', 101]]); assert.equal(row.vmLookup.state, 'known');
  assert.equal((await f.approve(known, { desktopId: f.ids(2, 101), replaceExisting: true })).desktopId, f.ids(2, 101)); await f.refused(() => f.approve(request, { desktopId: f.ids(2, 101), connection: 2 }), 'invalid_host_approval');
  const g = await machines(t, { count: 1 }); put(g, 1, 300); const old = g.ask(); assert.equal((await g.listed(old)).vmLookup.state, 'matched'); assert.equal((await g.approve(old, { node: 'pve', vmid: 300, serverMatch: true })).desktopId, 'pve-300');
});

test('R2 and R4: a dead one is named in every state and holds up nothing; not found only when all of them were read', async t => {
  const f = await machines(t, { count: 3 }); put(f, 2, 300); await f.fakes[0].set('silent'); const request = f.ask(), stranger = f.ask('b7654321-89ab-4def-8123-0123456789ab', 'DESK');
  const listed = await f.listed(request), dead = [{ connection: 1, name: '본사', errorCode: 'proxmox_unreachable' }];
  assert.deepEqual([listed.vmLookup.state, listed.vmLookup.unread], ['matched', dead]); const unknown = await f.listed(stranger);
  assert.deepEqual(unknown.vmLookup, { state: 'unavailable', errorCode: 'proxmox_unreachable', unread: dead }); assert.equal(unknown.localPcRegistration.allowed, true);
  // Nobody waits for it a second time.
  f.tick(20000); const started = performance.now(); f.hear(request); await f.requests.pendingResolved(); assert.ok(performance.now() - started < 300, 'the list waited for the dead one again');
  assert.equal((await f.approve(request, { connection: 2, node: 'pve', vmid: 300, serverMatch: true })).desktopId, 'pve-300');
  // One that reads only a part of its VMs, and a token that sees only some of them.
  await f.requests.lookup.reader(1).running?.promise; await f.fakes[0].set('ok'); f.fakes[0].answer = (seen, _req, res) => { if (seen.what !== 'config' || seen.vmid !== 100) return false; res.writeHead(500); res.end(); return true; }; f.fakes[2].rights = {}; f.tick(61000);
  // The one that was dead is read again beside the others; the next look at the list has its answer.
  await f.listed(stranger); await f.requests.lookup.reader(1).running?.promise;
  const partly = (await f.listed(stranger)).vmLookup; assert.equal(partly.state, 'unavailable'); assert.deepEqual(partly.unread.map(row => [row.connection, row.errorCode]), [[1, 'proxmox_lookup_incomplete'], [3, 'proxmox_permission_denied']]);
  // R5: all read, nowhere.
  f.fakes[0].answer = null; f.fakes[2].rights = { 'VM.Audit': 1 }; f.tick(61000); assert.deepEqual((await f.listed(stranger)).vmLookup, { state: 'not_found', unread: [] });
  // One that is switched off is neither read nor missing; without any nothing is known.
  off(f, 1); f.fakes[0].forget(); f.tick(61000); assert.deepEqual((await f.listed(stranger)).vmLookup, { state: 'not_found', unread: [] }); assert.equal(f.fakes[0].requests.length, 0);
  off(f, 1, 2, 3); assert.deepEqual((await f.listed(stranger)).vmLookup, { state: 'unavailable', errorCode: 'proxmox_not_configured', unread: [] });
});

test('each has its own pause between two reads and its own settings', async t => {
  const f = await machines(t); const request = f.ask(); await f.listed(request); const reads = k => f.fakes[k - 1].asked('cluster/resources').length; assert.deepEqual([reads(1), reads(2)], [1, 1]);
  // Ten more requests in the same seconds: no read more. New settings of one of them: that one is read again when its pause is over.
  for (let n = 0; n < 10; n++) { const other = f.ask(machineUuid(7, n + 1), 'PC-' + n); await f.listed(other); } assert.deepEqual([reads(1), reads(2)], [1, 1]);
  f.store.keepSetting('proxmox:2', f.vault.seal(f.fakes[1].settings({ expiresAt: 'x' }))); f.tick(16000); assert.equal((await f.listed(request)).vmLookup.state, 'not_found'); assert.equal(reads(2), 2);
  // Sealed with another key: only that one is out of use.
  f.store.keepSetting('proxmox:2', 'broken'); put(f, 1, 300); f.tick(61000); const listed = await f.listed(request);
  assert.deepEqual([listed.vmLookup.state, listed.vmLookup.vm.connection, listed.vmLookup.unread], ['matched', 1, [{ connection: 2, name: '지점', errorCode: 'proxmox_settings_unreadable' }]]);
});

test('R3: in two of them: both are shown, on and off, and none is chosen; the one that is off cannot be', async t => {
  const f = await machines(t); put(f, 1, 300); put(f, 2, 300, { status: 'stopped' }); const request = f.ask(), { vmLookup, localPcRegistration } = await f.listed(request);
  assert.deepEqual([vmLookup.state, vmLookup.count, vmLookup.places.map(place => [place.connection, place.connectionName, place.node, place.vmid, place.vmName, place.status, place.copy])], ['ambiguous', 2, [[1, '본사', 'pve', 300, 'NEW-1', 'running', false], [2, '지점', 'pve', 300, 'NEW-2', 'stopped', true]]]);
  assert.equal(localPcRegistration.allowed, false); for (const connection of [1, 2]) await f.refused(() => f.approve(request, { connection, node: 'pve', vmid: 300, serverMatch: true }), 'host_request_match_changed');
  f.hear(request); await f.refused(() => f.approve(request, { connection: 2, node: 'pve', vmid: 300 }), 'host_request_vm_stopped'); assert.equal(f.row((await f.approve(request, { connection: 1, node: 'pve', vmid: 300 })).desktopId).pve_conn, 1);
});

test('only an off copy in every Proxmox: it is called a copy and never chosen, and the machine can be a local PC', async t => {
  const f = await machines(t); put(f, 2, 300, { status: 'stopped' }); const request = f.ask(); let listed = await f.listed(request);
  assert.deepEqual([listed.vmLookup.state, listed.vmLookup.vm], ['copy', { connection: 2, connectionName: '지점', node: 'pve', vmid: 300, name: 'NEW-2' }]); assert.deepEqual(listed.candidates, []);
  for (const more of [{ serverMatch: true }, {}]) { f.hear(request); await f.refused(() => f.approve(request, { connection: 2, node: 'pve', vmid: 300, ...more }), more.serverMatch ? 'host_request_match_changed' : 'host_request_vm_stopped'); }
  put(f, 1, 300, { status: 'stopped' }); f.tick(61000); listed = await f.listed(request); assert.deepEqual([listed.vmLookup.state, listed.vmLookup.places.length, listed.localPcRegistration.allowed], ['copy', 2, true]);
  f.hear(request); assert.match((await f.approvePc(request)).desktopId, /^pc-/);
  // And afterwards it is not offered as its VM either (vm-link.test.mjs).
  f.online.add(f.rows()[0].split(' ')[0]); assert.ok((await f.candidates()).candidates.every(row => row.places.every(place => place.copy) && !row.ready));
});

test('R7: a local PC whose Host was installed again is a VM of the second Proxmox: one desktop, with everything of the first', async t => {
  const f = await machines(t, { hosts: true }), pc = f.pc({ fetched: true }); put(f, 2, 300); const mine = people(f.store, pc.id), request = f.ask(), listed = await f.listed(request);
  assert.deepEqual([listed.sameMachine.desktopId, listed.sameMachine.kind, listed.sameMachine.connection], [pc.id, 'pc', null]); const input = { connection: 2, node: 'pve', vmid: 300, serverMatch: true, replaceExisting: true };
  await f.refused(() => f.approve(request, input), 'host_request_same_desktop_required');
  const { desktopId } = await f.approve(request, { ...input, sameDesktopId: pc.id }); assert.deepEqual([f.row(desktopId).name, f.row(desktopId).former_id, f.row(desktopId).pve_conn], ['회계 PC', pc.id, 2]); assert.deepEqual(people(f.store, desktopId), mine); assert.equal(f.row(pc.id), undefined);
});

for (const [name, leave] of [['its first Proxmox is dead', f => f.fakes[0].set('refused')], ['the original is off there', f => { f.fakes[0].vms.get(100).status = 'stopped'; }], ['it is gone there', f => { f.fakes[0].vms.delete(100); }], ['that Proxmox is not used any more', f => { off(f, 1); }]])
  test(`R7-1: a VM that was moved to the second Proxmox and got its Host anew (${name}): moved and replaced in one approval`, async t => {
    const f = await machines(t, { hosts: true }), id = f.ids(1, 100), uuid = machineUuid(1, 100); f.store.assign('machine-user', id, f.admin); const mine = people(f.store, id);
    put(f, 2, 300, { uuid }); await leave(f); const request = f.ask(uuid, 'MOVED'), listed = await f.listed(request);
    assert.deepEqual([listed.sameMachine?.desktopId, listed.sameMachine?.connection, listed.sameMachine?.connectionName], [id, 1, '본사'], JSON.stringify(listed.vmLookup));
    // Found in two places it is the administrator who says which one; the answer of the server is used where there is one.
    const input = { connection: 2, node: 'pve', vmid: 300, replaceExisting: true, ...(listed.vmLookup.state === 'matched' ? { serverMatch: true } : {}) };
    await f.refused(() => f.approve(request, input), 'host_request_same_desktop_required'); f.hear(request);
    assert.equal((await f.approve(request, { ...input, sameDesktopId: id })).desktopId, id); const row = f.row(id); assert.deepEqual([row.pve_conn, row.pve_vmid, row.pve_available, row.pve_power_error], [2, 300, 1, null]);
    assert.deepEqual(people(f.store, id), mine); assert.equal(f.store.db.prepare('SELECT hostname FROM hosts WHERE desktop_id=?').get(id).hostname, 'MOVED'); assert.deepEqual(f.events('desktop_vm_relocated'), [`${id}:pve:100:pve:300:1:2`]);
  });

test('a copy that runs beside its original, which runs as well: the original keeps its desktop', async t => {
  const f = await machines(t, { hosts: true }), id = f.ids(1, 100), uuid = machineUuid(1, 100); f.store.assign('machine-user', id, f.admin); put(f, 2, 300, { uuid });
  const request = f.ask(uuid, 'COPY'), listed = await f.listed(request); assert.deepEqual([listed.vmLookup.state, listed.sameMachine], ['ambiguous', null]);
  await f.refused(() => f.approve(request, { connection: 2, node: 'pve', vmid: 300, sameDesktopId: id, replaceExisting: true }), 'host_request_same_desktop_required');
  const before = f.row(id), { desktopId } = await f.approve(request, { connection: 2, node: 'pve', vmid: 300 }); assert.notEqual(desktopId, id); assert.deepEqual(f.row(id), before); assert.equal(people(f.store, id).length, 1); assert.equal(people(f.store, desktopId).length, 0);
});

test('R7-2: the Proxmox of a registered VM died and the Host was installed again: it goes on as a local PC; while its VM runs there it does not', async t => {
  const f = await machines(t, { hosts: true }), id = f.ids(2, 101), uuid = machineUuid(2, 101); f.store.assign('machine-user', id, f.admin); const mine = people(f.store, id);
  // Alive, and running in the SECOND one: no local PC, whatever the first one says.
  const request = f.ask(uuid, 'AGAIN'); assert.equal((await f.listed(request)).localPcRegistration.allowed, false); const input = { desktopId: id, replaceExisting: true };
  await f.refused(() => f.approvePc(request, input), 'host_request_matches_vm');
  await f.fakes[1].set('refused'); f.tick(61000); const listed = await f.listed(request); assert.deepEqual([listed.vmLookup.state, listed.vmLookup.unread.map(row => row.connection), listed.localPcRegistration.allowed, listed.localPcRegistration.existingDesktopId], ['unavailable', [2], true, id]);
  const before = dump(f.store), { desktopId } = await f.approvePc(request, input); assert.match(desktopId, /^pc-/); assert.equal(f.row(desktopId).former_id, id); assert.deepEqual(people(f.store, desktopId), mine); assert.equal(f.row(id), undefined);
  assert.deepEqual(dump(f.store).desktops.filter(row => row.id !== desktopId), before.desktops.filter(row => row.id !== id), 'the VM of the first one with the same number is as it was');
});

test('the settings of a Proxmox that was read change before the approval is saved: refused; those of one that was not do not matter', async t => {
  const f = await machines(t, { hosts: true }); put(f, 2, 300); const request = f.ask(); await f.listed(request); const input = { connection: 2, node: 'pve', vmid: 300, serverMatch: true };
  const again = (n, more) => { const identity = f.proxmox.machineIdentity.bind(f.proxmox); f.proxmox.machineIdentity = async (...args) => { const value = await identity(...args); f.proxmox.machineIdentity = identity; const key = n === 1 ? 'proxmox' : 'proxmox:' + n; f.store.keepSetting(key, f.vault.seal(f.fakes[n - 1].settings(more))); return value; }; };
  again(2, { expiresAt: 'x' }); await assert.rejects(f.approve(request, input), { code: 'proxmox_settings_changed' }); assert.equal(f.row('pve-300'), undefined);
  f.tick(16000); await f.listed(request); again(1, { expiresAt: 'x' });
  // "The only one" was said by both of them; a place that the administrator names is asked in its own Proxmox only.
  await assert.rejects(f.approve(request, input), { code: 'host_request_match_changed' }); again(1, { expiresAt: 'y' }); assert.equal((await f.approve(request, { ...input, serverMatch: undefined })).desktopId, 'pve-300');
  // No Proxmox runs it: that was said by all of them.
  const pc = f.ask('b7654321-89ab-4def-8123-0123456789ab', 'DESK'); f.tick(16000); await f.listed(pc); f.hear(pc); let asked = 0;
  await assert.rejects(f.requests.approveLocalPc(pc.id, { name: 'x', acknowledgeCode: true, acknowledgeUnlinked: true }, () => { if (++asked === 2) f.store.keepSetting('proxmox:2', f.vault.seal(f.fakes[1].settings({ expiresAt: 'y' }))); return f.admin; }), error => ['proxmox_settings_changed', 'host_request_matches_vm'].includes(error.code) || assert.fail(error.code ?? error));
});

test('V7: a number that was deleted and given to a new VM: a desktop of its own, with the name of the new VM', async t => {
  const f = await machines(t, { hosts: true }), old = f.ids(2, 101); f.store.assign('machine-user', old, f.admin); put(f, 2, 101, { name: 'FRESH' }); const request = f.ask(somePc, 'FRESH-PC'), { vmLookup } = await f.listed(request);
  assert.deepEqual([vmLookup.state, vmLookup.vm.replacesName, vmLookup.vm.desktopId], ['matched', f.store.desktopName(old), old]);
  const { desktopId } = await f.approve(request, { connection: 2, node: 'pve', vmid: 101, serverMatch: true, replaceExisting: true }); assert.notEqual(desktopId, old); assert.equal(f.row(desktopId).name, 'FRESH'); assert.equal(people(f.store, desktopId).length, 0); assert.equal(f.row(f.ids(1, 101)).pve_conn, 1);
});

test('V5: a machine with a new UUID: nobody inherits by itself; the desktop an administrator names goes on with its people', async t => {
  // The UUID of a VM was changed in its options.
  const f = await machines(t, { hosts: true }), id = f.ids(2, 101); f.store.assign('machine-user', id, f.admin); const mine = people(f.store, id); put(f, 2, 101, { uuid: somePc }); const request = f.ask(somePc, 'NEW-BOARD'); const listed = await f.listed(request);
  assert.equal(listed.sameMachine, null); const input = { connection: 2, node: 'pve', vmid: 101, serverMatch: true };
  f.online.add(id); await f.refused(() => f.approve(request, { ...input, previousDesktopId: id }), 'host_request_previous_online'); f.online.clear();
  await f.refused(() => f.approve(request, { ...input, previousDesktopId: 'pve-5' }), 'desktop_not_found'); await f.refused(() => f.approve(request, { ...input, previousDesktopId: id, sameDesktopId: id }), 'invalid_host_approval');
  assert.equal((await f.approve(request, { ...input, previousDesktopId: id })).desktopId, id); assert.deepEqual(people(f.store, id), mine); assert.equal(f.row(id).pve_machine_uuid, somePc); assert.deepEqual(f.events('desktop_machine_changed'), [id]); assert.equal(f.store.registeredVmTargets(2).find(row => row.desktopId === id).expectedUuid, somePc);
  assert.equal((await f.approve(request, { ...input, previousDesktopId: id })).desktopId, id, 'pressed twice');
  // A real PC that became a VM with another UUID, and a VM that became a real PC.
  const pc = f.pc({ uuid: 'b7654321-89ab-4def-8123-0123456789ab', fetched: true }), had = people(f.store, pc.id), next = 'c7654321-89ab-4def-8123-0123456789ab'; put(f, 1, 300, { uuid: next }); const virtual = f.ask(next, 'P2V'); f.tick(61000); await f.listed(virtual);
  const { desktopId: vm } = await f.approve(virtual, { connection: 1, node: 'pve', vmid: 300, serverMatch: true, previousDesktopId: pc.id }); assert.deepEqual([vm, f.row(vm).former_id, f.row(vm).name], ['pve-300', pc.id, '회계 PC']); assert.deepEqual(people(f.store, vm), had);
  const board = 'd7654321-89ab-4def-8123-0123456789ab', real = f.ask(board, 'V2P'); await f.fakes[0].set('refused'); f.tick(61000); await f.listed(real); f.hear(real);
  const { desktopId: back } = await f.approvePc(real, { previousDesktopId: vm }); assert.match(back, /^pc-/); assert.equal(f.row(back).former_id, vm); assert.deepEqual(people(f.store, back), had); assert.equal(f.store.db.prepare('SELECT machine_uuid FROM local_pc_approvals WHERE desktop_id=?').get(back).machine_uuid, board);
  // A machine that has a desktop of its own does not take over another one.
  const again = f.ask(board, 'V2P'); await f.listed(again); f.hear(again); await f.refused(() => f.approvePc(again, { previousDesktopId: id }), 'host_request_same_desktop_required');
});

test('R9: two real PCs with one UUID: the second does not inherit from the first one while that is on', async t => {
  const f = await machines(t), pc = f.pc({ fetched: true }); f.online.add(pc.id); const other = f.ask(somePc, 'SECOND-PC'), listed = await f.listed(other); assert.deepEqual([listed.localPcRegistration.allowed, listed.localPcRegistration.reason], [false, 'local_pc_uuid_shared']);
  f.hear(other); await f.refused(() => f.approvePc(other, { desktopId: pc.id, replaceExisting: true }), 'local_pc_uuid_shared');
});

test('the UUID of a board whose maker wrote none is nobody\'s: a VM that was given the same one is not that PC', async t => {
  for (const uuid of ['03000200-0400-0500-0006-000700080009', '11111111-1111-1111-1111-111111111111', '4c4c4544-0000-2010-8020-80c04f202020']) {
    const f = await machines(t); put(f, 2, 300, { uuid }); const request = f.ask(uuid, 'NO-NAME'), listed = await f.listed(request); assert.deepEqual([listed.vmLookup.state, listed.localPcRegistration.allowed], ['not_found', true]);
  }
});
