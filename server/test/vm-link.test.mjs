// A desktop is this VM from now on, and a VM is a local PC from now on (docs/design-multi-proxmox.md chapters 5 and 6: C1 to
// C16, V2 and V3 by hand, 6.4), over real HTTPS fakes of two Proxmox servers with the same node name and the same VM IDs.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { tokenHash, newToken } from '../src/security.mjs';
import { dump, machines, machineUuid, people, somePc } from './helpers/machines.mjs';

const byKey = rows => [...rows].sort((a, b) => JSON.stringify(a) < JSON.stringify(b) ? -1 : 1);
const same = (actual, expected) => { for (const name of Object.keys(actual)) assert.deepEqual(byKey(actual[name]), byKey(expected[name]), name); };
// The PC is VM 101 of the second Proxmox.
const withVm = (f, { vmid = 101, k = 2, status = 'running', uuid = somePc } = {}) => { f.fakes[k - 1].vms.set(vmid, { ...f.fakes[k - 1].vms.get(vmid) ?? f.fakes[k - 1].vms.values().next().value, uuid, name: 'ACCOUNTING', status }); };

test('C1: a local PC goes on as the VM it is: every table, before and after', async t => {
  const f = await machines(t); withVm(f); const pc = f.pc(), other = f.pc({ uuid: 'b7654321-89ab-4def-8123-0123456789ab', name: '안내 데스크' }); f.online.add(pc.id);
  f.store.keepSetting('vm_late_start', JSON.stringify({ [pc.id]: { task: 'x', since: 1 }, [other.id]: { task: 'y', since: 2 } })); f.store.keepSetting('vm_away', JSON.stringify({ [pc.id]: 1, [other.id]: 2 }));
  const before = dump(f.store), result = await f.link(pc.id, [2, 101]), after = dump(f.store), id = result.desktopId, now = f.now();
  assert.deepEqual(result, { desktopId: 'pve-101', formerId: pc.id });
  const moved = rows => rows.map(row => row.desktop_id === pc.id ? { ...row, desktop_id: id } : row), expected = { ...before };
  for (const name of ['assignments', 'hosts', 'usage_connections']) expected[name] = moved(before[name]);
  for (const name of ['local_pc_approvals', 'pc_wake']) expected[name] = before[name].filter(row => row.desktop_id !== pc.id);
  // Every column: a missing UUID would end following, Console and a forced stop.
  const source = before.desktops.find(row => row.id === pc.id);
  expected.desktops = [...before.desktops.filter(row => row.id !== pc.id), { ...source, id, kind: 'vm', former_id: pc.id, pve_conn: 2, pve_node: 'pve', pve_vmid: 101, pve_available: 1, pve_machine_uuid: somePc, pve_machine_checked_at: now,
    pve_power_status: 'running', pve_power_checked_at: now, pve_power_error: null, pve_seen_at: now, pve_os_type: 'win11', pve_os_family: 'windows', pve_os_source: 'proxmox-config' }];
  const sealed = row => row.desktop_id === id ? { ...row, credentials_sealed: 'new' } : row;
  after.host_requests = after.host_requests.map(sealed); expected.host_requests = moved(before.host_requests).map(sealed);
  expected.settings = before.settings.map(row => ['vm_late_start', 'vm_away'].includes(row.key) ? { ...row, value: JSON.stringify({ [other.id]: JSON.parse(row.value)[other.id] }) } : row);
  expected.audit_events = [...before.audit_events, { ...after.audit_events.at(-1), event: 'desktop_kind_changed', actor: f.admin, subject: `${pc.id}:${id}` }];
  same(after, expected); assert.deepEqual(f.store.db.prepare('PRAGMA foreign_key_check').all(), []);
  // C9: the same token opens the channel as the new desktop; a Host that had not fetched it yet gets it with the new id.
  assert.equal(f.store.authenticateHost(tokenHash(pc.token)).desktop_id, id);
  assert.deepEqual(f.requests.status({ requestId: pc.requestId, requestKey: pc.key }).credentials, { hostId: pc.hostId, hostToken: pc.token, desktopId: id });
  // The Host's channel and what this process remembered go with the old id; the other Proxmox was not asked at all.
  assert.deepEqual(f.changed, [[pc.id]]); assert.equal(f.fakes[0].requests.length, 0);
});

test('and back (6.4), with the Proxmox dead and never asked: every table as at the start, but for the ids', async t => {
  const f = await machines(t); withVm(f); const pc = f.pc(); f.online.add(pc.id); const start = dump(f.store);
  const { desktopId: vm } = await f.link(pc.id, [2, 101]); await f.fakes[1].set('refused'); f.fakes[1].forget();
  const before = dump(f.store), { desktopId: id, formerId } = await f.back(vm), after = dump(f.store);
  assert.equal(formerId, vm); assert.match(id, /^pc-[0-9a-f-]{36}$/); assert.notEqual(id, pc.id); assert.equal(f.fakes[0].requests.length + f.fakes[1].requests.length, 0);
  // Against the state before it, and against the start.
  const as = (rows, from) => rows.map(row => row.desktop_id === from ? { ...row, desktop_id: id } : row), sealed = rows => rows.map(row => ({ ...row, credentials_sealed: row.credentials_sealed && 'sealed' }));
  for (const [then, from] of [[before, vm], [start, pc.id]]) {
    for (const name of ['assignments', 'hosts', 'usage_connections', 'host_diagnostics', 'host_diagnostic_events', 'users', 'desktop_groups', 'host_enrollments', 'power_tasks']) assert.deepEqual(byKey(after[name]), byKey(as(then[name], from)), name);
    assert.deepEqual(sealed(after.host_requests), sealed(as(then.host_requests, from)));
  }
  assert.deepEqual(after.local_pc_approvals, [{ desktop_id: id, host_id: pc.hostId, machine_uuid: somePc, approved_at: f.now(), actor: f.admin }]);
  // The wake addresses come again with the Host's next report.
  assert.deepEqual(after.pc_wake, []);
  assert.deepEqual(after.desktops, [{ ...start.desktops.find(row => row.id === pc.id), id, former_id: vm }], 'no column of the VM is left');
  assert.deepEqual(after.settings.filter(row => row.key !== 'retired_desktop_ids'), start.settings); assert.equal(f.store.setting('retired_desktop_ids'), JSON.stringify([vm]));
  assert.equal(f.store.authenticateHost(tokenHash(pc.token)).desktop_id, id); assert.deepEqual(f.changed.at(-1), [vm]);
  // Once more the other way: the id it had is not given a second time.
  await f.fakes[1].set('ok'); f.online.add(id); assert.deepEqual(await f.link(id, [2, 101]), { desktopId: 'pve-10000000101', formerId: id });
});

test('C14: a failure at any statement leaves everything as it was, both ways', async t => {
  const f = await machines(t), prepare = f.store.db.prepare.bind(f.store.db); withVm(f); let id = f.pc().id;
  for (const way of ['link', 'back']) {
    f.online.add(id); const before = dump(f.store); let failAt = 0, done = false, runs = 0;
    while (!done) {
      runs++; let left = ++failAt;
      f.store.db.prepare = sql => { const statement = prepare(sql); if (!/^\s*(INSERT|UPDATE|DELETE)/i.test(sql)) return statement; return { run: (...values) => { if (--left === 0) throw Error('injected'); return statement.run(...values); } }; };
      try { id = (await (way === 'link' ? f.link(id, [2, 101]) : f.back(id))).desktopId; done = true; } catch (error) { assert.equal(error.message, 'injected'); } finally { delete f.store.db.prepare; }
      if (!done) { assert.deepEqual(dump(f.store), before, `${way}, statement ${failAt}`); assert.equal(f.store.db.isTransaction, false); }
    }
    assert.ok(runs > 12, `${way}: ${runs} statements were reached`);
  }
});

test('a VM that is off while the Host is connected is a copy: no list offers it and nothing links it, whatever is confirmed', async t => {
  const f = await machines(t); withVm(f, { status: 'stopped' }); const pc = f.pc(); f.online.add(pc.id);
  const [found] = (await f.candidates()).candidates; assert.deepEqual([found.desktopId, found.places.length, found.places[0].copy, found.places[0].status, found.ready], [pc.id, 1, true, 'stopped', false]);
  await f.refused(() => f.link(pc.id, [2, 101]), 'vm_is_copy'); await f.refused(() => f.link(pc.id, [2, 101], { confirmOff: true, endSessions: true }), 'vm_is_copy');
  // It is the only VM with this UUID, and it stays a copy when the original is found beside it.
  withVm(f, { k: 1, vmid: 100 }); f.tick(61000); const [both] = (await f.candidates()).candidates;
  assert.deepEqual(both.places.map(place => [place.connection, place.copy]), [[1, false], [2, true]]); assert.equal(both.ready, true);
  await f.refused(() => f.link(pc.id, [2, 101], { confirmOff: true }), 'vm_is_copy');
  // The Host comes in while Proxmox is being asked: what was confirmed for a silent one does not count any more.
  f.online.clear(); const status = f.proxmox.vmStatus.bind(f.proxmox); f.proxmox.vmStatus = async (...args) => { const value = await status(...args); setImmediate(() => f.online.add(pc.id)); await new Promise(resolve => setTimeout(resolve, 20)); return value; };
  await f.refused(() => f.link(pc.id, [2, 101], { confirmOff: true }), 'vm_is_copy');
});

test('C2: both off: nobody can tell, so each one is confirmed', async t => {
  const f = await machines(t); withVm(f, { status: 'stopped' }); const pc = f.pc();
  const [found] = (await f.candidates()).candidates; assert.deepEqual([found.online, found.places[0].copy, found.ready], [false, false, false]);
  await f.refused(() => f.link(pc.id, [2, 101]), 'vm_off_confirmation_required');
  assert.deepEqual(await f.link(pc.id, [2, 101], { confirmOff: true }), { desktopId: 'pve-101', formerId: pc.id }); assert.equal(f.row('pve-101').pve_power_status, 'stopped');
});

test('C4: a power action under way is waited for', async t => {
  const f = await machines(t); withVm(f); const pc = f.pc();
  f.store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,active,submitted_at,guard_until,config_stamp) VALUES('p',?,?,'start','running',1,?,?,'x')").run(pc.id, f.user, f.now(), f.now());
  await f.refused(() => f.link(pc.id, [2, 101], { endSessions: true }), 'power_in_progress');
  f.store.db.prepare('UPDATE power_tasks SET active=0').run(); const { desktopId } = await f.link(pc.id, [2, 101]);
  f.store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,active,submitted_at,guard_until,config_stamp) VALUES('q',?,?,'start','running',1,?,?,'x')").run(desktopId, f.user, f.now(), f.now());
  await f.refused(() => f.back(desktopId), 'power_in_progress');
});

test('C6: found in two Proxmox servers: not together with others, one is chosen', async t => {
  const f = await machines(t); withVm(f); withVm(f, { k: 1, vmid: 100 }); const pc = f.pc(); f.online.add(pc.id);
  const { candidates, unread } = await f.candidates(); assert.deepEqual(unread, []);
  assert.deepEqual(candidates[0].places.map(place => [place.connection, place.connectionName, place.node, place.vmid, place.vmName, place.status, place.copy, place.takenBy, place.consoleReady]), [[1, '본사', 'pve', 100, 'ACCOUNTING', 'running', false, null, true], [2, '지점', 'pve', 101, 'ACCOUNTING', 'running', false, null, true]]);
  assert.equal(candidates[0].ready, false); assert.equal((await f.link(pc.id, [1, 100])).desktopId, 'pve-100'); assert.equal(f.row('pve-100').pve_conn, 1);
});

test('C7: the VM is a desktop already: nothing is joined by itself; told to, who has no rights there gets theirs and the connected Host stays', async t => {
  const f = await machines(t, { hosts: true }), uuid = machineUuid(2, 101), vm = f.ids(2, 101), pc = f.pc({ uuid }), second = f.store.addUser({ name: 'machine-second', role: 'user', passwordHash: 'fake-no-login' });
  f.store.assign('machine-second', pc.id, f.admin); f.store.assign('machine-user', vm, f.admin);
  const [found] = (await f.candidates()).candidates; assert.deepEqual([found.desktopId, found.places[0].takenBy, found.ready], [pc.id, { id: vm, name: f.store.desktopName(vm) }, false]);
  const told = await f.refused(() => f.link(pc.id, [2, 101]), 'vm_already_registered'); assert.deepEqual(told.details, { id: vm, name: f.store.desktopName(vm), same: true });
  await f.refused(() => f.link(pc.id, [2, 101], { joinInto: f.ids(2, 100) }), 'vm_already_registered');
  // Both Hosts are there at once: two machines with one UUID.
  f.online.add(pc.id).add(vm); await f.refused(() => f.link(pc.id, [2, 101], { joinInto: vm }), 'local_pc_uuid_shared'); f.online.delete(vm);
  const [own] = people(f.store, vm).filter(row => row.username === 'machine-user'), kept = { ...f.row(vm) };
  assert.deepEqual(await f.link(pc.id, [2, 101], { joinInto: vm }), { desktopId: vm, formerId: pc.id });
  const after = people(f.store, vm), mine = after.find(row => row.username === 'machine-user'); assert.deepEqual(after.map(row => row.username), ['machine-admin', 'machine-second', 'machine-user']);
  assert.deepEqual([mine.clipboard, mine.devices, mine.favorite], [own.clipboard, own.devices, 1], 'the rights of the VM, the marks of either');
  assert.equal(f.store.authenticateHost(tokenHash(pc.token))?.desktop_id, vm, 'the machine has the token of the connected one'); assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM hosts WHERE desktop_id=?').get(vm).n, 1);
  assert.deepEqual([f.row(vm).name, f.row(vm).former_id, f.row(vm).pve_vmid], [kept.name, pc.id, 101]); assert.ok(second);
  // Neither is connected: the one heard last. Here the Host of the VM.
  const g = await machines(t, { hosts: true }), there = g.ids(2, 101), old = g.pc({ uuid }); g.store.db.prepare('UPDATE hosts SET last_seen_at=? WHERE desktop_id=?').run(old.now + 1000, there);
  await g.link(old.id, [2, 101], { joinInto: there }); assert.equal(g.store.authenticateHost(tokenHash(old.token)), undefined); assert.equal(g.store.db.prepare('SELECT count(*) AS n FROM hosts WHERE desktop_id=?').get(there).n, 1);
});

test('C8: a row without a Host under that number lets go; one of the same machine becomes the desktop', async t => {
  const f = await machines(t); withVm(f); const pc = f.pc(); f.online.add(pc.id);
  f.store.syncProxmox([{ vmid: 101, node: 'pve', name: 'GONE', status: 'running', machineUuid: machineUuid(9, 9) }], f.admin, Date.now(), 2);
  const old = f.ids(2, 101), { desktopId: made } = await f.link(pc.id, [2, 101]); assert.notEqual(made, old, 'the id of another machine is not given again'); assert.deepEqual(f.rows(), [`${made} 2:101 회계 PC`]); assert.deepEqual(f.events('desktop_deleted'), [old]);
  const g = await machines(t); withVm(g); const other = g.pc(); g.online.add(other.id); g.store.syncProxmox([{ vmid: 101, node: 'pve', name: 'SAME', status: 'running', machineUuid: somePc }], g.admin, Date.now(), 2);
  const row = g.ids(2, 101); assert.deepEqual(await g.link(other.id, [2, 101]), { desktopId: row, formerId: other.id }); assert.deepEqual(g.rows(), [`${row} 2:101 회계 PC`]); assert.equal(people(g.store, row).length, 2);
  // The same number in the other Proxmox is another VM: its row stays.
  const h = await machines(t, { hosts: true }); withVm(h, { vmid: 300 }); h.fakes[0].vms.set(300, { ...h.fakes[0].vms.get(100), uuid: machineUuid(1, 300) }); h.store.syncProxmox([{ vmid: 300, node: 'pve', name: 'OTHER', status: 'running', machineUuid: machineUuid(1, 300) }], h.admin, Date.now(), 1);
  const third = h.pc(); h.online.add(third.id); assert.equal((await h.link(third.id, [2, 300])).desktopId, 'pve-10000000300'); assert.equal(h.row('pve-300').name, 'OTHER');
});

test('C10: an old locked Host without a usable Console is unlocked first; any other locked one is linked', async t => {
  for (const [host, rights, expected] of [[{ capabilities: { consoleRecoveryReason: 'windows_session_locked' } }, false, 'unlock_first'], [{ capabilities: { consoleRecoveryReason: 'windows_session_locked' } }, true, null],
    [{ lockStream: true, capabilities: { windowsLocked: true } }, false, null], [{ capabilities: { consoleRecoveryReason: null } }, false, null]]) {
    const hosts = new Map(), f = await machines(t); withVm(f); const pc = f.pc(); f.online.add(pc.id); hosts.set(pc.id, host); f.m.relay = { hosts };
    if (!rights) delete f.fakes[1].rights['VM.Console'];
    // C11: said before anything is pressed.
    assert.equal((await f.candidates()).candidates[0].places[0].consoleReady, rights);
    if (expected) await f.refused(() => f.link(pc.id, [2, 101]), expected); else assert.equal((await f.link(pc.id, [2, 101])).desktopId, 'pve-101');
  }
});

test('C13: two administrators: the same VM is a success for both, another one is not', async t => {
  const f = await machines(t); withVm(f); withVm(f, { k: 1, vmid: 100 }); const pc = f.pc(); f.online.add(pc.id);
  const [first, second] = await Promise.all([f.link(pc.id, [2, 101]), f.link(pc.id, [2, 101])]); assert.deepEqual(first, second); assert.deepEqual(await f.link(pc.id, [2, 101]), first);
  await f.refused(() => f.link(pc.id, [1, 100]), 'desktop_changed'); assert.equal(f.events('desktop_kind_changed').length, 1);
  const back = await Promise.all([f.back(first.desktopId), f.back(first.desktopId)]); assert.deepEqual(back[0], back[1]); assert.equal(f.rows().length, 1);
  await f.refused(() => f.back(back[0].desktopId), 'local_pc_already_registered'); await f.refused(() => f.back('pve-999'), 'desktop_not_found');
});

test('C15: the settings of that Proxmox change, or it is switched off, while it is being read: nothing is saved', async t => {
  for (const change of [f => f.store.transaction(() => f.store.keepSetting('proxmox:2', f.vault.seal(f.fakes[1].settings({ expiresAt: 'x' })))), f => f.store.keepSetting('proxmox_connections', JSON.stringify({ next: 3, items: { 1: { name: '본사' }, 2: { name: '지점', off: true } } }))]) {
    const f = await machines(t); withVm(f); const pc = f.pc(); f.online.add(pc.id);
    const status = f.proxmox.vmStatus.bind(f.proxmox); f.proxmox.vmStatus = async (...args) => { const value = await status(...args); change(f); return value; };
    await assert.rejects(f.link(pc.id, [2, 101]), { code: 'proxmox_settings_changed' }); assert.deepEqual(f.rows(), [`${pc.id} 회계 PC`]);
  }
  // Settings of the other one are none of its business.
  const g = await machines(t); withVm(g); const pc = g.pc(); g.online.add(pc.id);
  const status = g.proxmox.vmStatus.bind(g.proxmox); g.proxmox.vmStatus = async (...args) => { const value = await status(...args); g.store.keepSetting('proxmox', g.vault.seal(g.fakes[0].settings({ expiresAt: 'x' }))); return value; };
  assert.equal((await g.link(pc.id, [2, 101])).desktopId, 'pve-101');
});

test('another machine, no VM, no such Proxmox, one that is silent or switched off: refused, nothing changed', async t => {
  const f = await machines(t), pc = f.pc(); f.online.add(pc.id);
  await f.refused(() => f.link(pc.id, [2, 101]), 'vm_uuid_mismatch'); await f.refused(() => f.link(pc.id, [2, 999]), 'vm_not_found'); await f.refused(() => f.link(pc.id, [3, 101]), 'proxmox_not_configured');
  for (const place of [{ connection: '2' }, { connection: 0 }, { node: '../x' }, { vmid: 99 }, { confirmOff: 1 }, { more: true }]) await f.refused(() => f.link(pc.id, [2, 101], place), Object.hasOwn(place, 'more') ? 'unexpected_field' : 'invalid_vm_link');
  withVm(f); await f.fakes[1].set('silent'); await f.refused(() => f.link(pc.id, [2, 101]), 'proxmox_unreachable'); await f.fakes[1].set('ok');
  f.store.keepSetting('proxmox_connections', JSON.stringify({ next: 3, items: { 2: { off: true } } })); await f.refused(() => f.link(pc.id, [2, 101]), 'proxmox_not_configured');
  await f.refused(() => f.link('pc-none', [1, 100]), 'desktop_not_found');
});

// Seen with two real ones: for most of a minute after a VM had been moved, looking for it told the old place.
test('candidates: looked for by the administrator, a desktop is where it is now, not where it was a minute ago; nobody reads more than every five seconds', async t => {
  const f = await machines(t); withVm(f, { k: 1 }); const pc = f.pc(); f.online.add(pc.id); const { desktopId: vm } = await f.link(pc.id, [1, 101]); f.online.add(vm);
  const shown = async query => (await f.candidates(query)).candidates.map(row => [row.places.map(place => [place.connection, place.vmid, place.status, !!place.current]), row.ready]), reads = () => f.fakes.map(fake => fake.requests.filter(seen => seen.what === 'config').length);
  f.tick(20000); assert.deepEqual(await shown({ id: vm }), [[[[1, 101, 'running', true]], false]]);
  // Moved: it is gone here and runs there.
  f.fakes[0].vms.delete(101); withVm(f, { vmid: 100 }); f.tick(6000); assert.deepEqual(await shown({ id: vm }), [[[[2, 100, 'running', false]], true]]);
  for (const fake of f.fakes) fake.forget(); f.tick(4000); await shown({ id: vm }); assert.ok(reads().every(count => count <= 1), 'pressed again at once: only the places that were found are asked');
  // The list of every local PC is looked at all the time: it goes on with what was read within the minute.
  const other = f.pc({ uuid: 'b7654321-89ab-4def-8123-0123456789ab' }); f.online.add(other.id); withVm(f, { k: 1, vmid: 100, uuid: 'b7654321-89ab-4def-8123-0123456789ab' });
  f.tick(20000); assert.deepEqual(await shown(), []); assert.deepEqual(await shown({ id: other.id }), [[[[1, 100, 'running', false]], true]]); assert.equal((await shown()).length, 1);
});

test('candidates: one Proxmox that is dead is named, and holds up neither the others nor the page; one that is off is not read', async t => {
  const f = await machines(t, { count: 3 }); withVm(f); const pc = f.pc(); f.online.add(pc.id); await f.fakes[0].set('silent');
  const started = performance.now(), { candidates, unread, checkedAt } = await f.candidates(); assert.ok(performance.now() - started < 3000);
  assert.equal(candidates.length, 1); assert.equal(candidates[0].ready, true); assert.deepEqual(unread, [{ connection: 1, name: '본사', errorCode: 'proxmox_unreachable' }]); assert.ok(Date.parse(checkedAt));
  // Not every VM of it could be read: another one may be this machine, too.
  f.tick(61000); f.fakes[1].answer = (seen, req, res) => { if (seen.what !== 'config' || seen.vmid !== 100) return false; res.writeHead(500); res.end(); return true; };
  const partly = await f.candidates(); assert.equal(partly.candidates[0].ready, false); assert.deepEqual(partly.unread.map(row => [row.connection, row.errorCode]), [[1, 'proxmox_unreachable'], [2, 'proxmox_lookup_incomplete']]);
  f.store.keepSetting('proxmox_connections', JSON.stringify({ next: 4, items: { 1: { off: true } } })); f.fakes[0].forget(); f.fakes[1].answer = null; f.tick(61000);
  assert.deepEqual((await f.candidates()).unread, []); assert.equal(f.fakes[0].requests.length, 0);
  // Of one connection, and of one desktop.
  assert.equal((await f.candidates({ connection: 3 })).candidates.length, 0); assert.equal((await f.candidates({ connection: 2 })).candidates.length, 1);
  await assert.rejects(f.candidates({ id: 'pc-none' }), { code: 'desktop_not_found' }); const lone = f.pc({ uuid: 'b7654321-89ab-4def-8123-0123456789ab' });
  assert.deepEqual((await f.candidates({ id: lone.id })).candidates.map(row => [row.desktopId, row.places, row.ready]), [[lone.id, [], false]]);
});

test('V2: a VM that was moved to another Proxmox: found by hand, the same id and people; nothing of the old place is left', async t => {
  const f = await machines(t, { hosts: true }), id = f.ids(1, 100), uuid = machineUuid(1, 100); f.store.assign('machine-user', id, f.admin); f.online.add(id);
  f.fakes[1].vms.set(150, { ...f.fakes[0].vms.get(100), name: 'MOVED', tags: 'x' }); f.fakes[0].vms.get(100).status = 'stopped';
  // Nothing goes there by itself, also not when the old one is gone for good.
  await f.round(1); assert.equal(f.row(id).pve_conn, 1); f.fakes[0].vms.delete(100); f.tick(61000); await f.round(1); assert.deepEqual([f.row(id).pve_conn, f.row(id).pve_vmid], [1, 100]);
  f.store.keepSetting('vm_late_start', JSON.stringify({ [id]: { task: 'x', since: 1 } })); f.store.keepSetting('vm_away', JSON.stringify({ [id]: 1 }));
  const [found] = (await f.candidates({ id })).candidates; assert.deepEqual([found.kind, found.places.map(place => [place.connection, place.vmid, place.copy, place.current]), found.ready], ['vm', [[2, 150, false, undefined]], true]);
  const before = dump(f.store), mine = people(f.store, id); assert.deepEqual(await f.link(id, [2, 150]), { desktopId: id, formerId: null }); const after = dump(f.store);
  assert.deepEqual(f.events('desktop_vm_relocated'), [`${id}:pve:100:pve:150:1:2`]); assert.deepEqual([f.store.setting('vm_late_start'), f.store.setting('vm_away')], ['{}', '{}']);
  for (const name of Object.keys(after)) if (!['desktops', 'settings', 'audit_events'].includes(name)) assert.deepEqual(after[name], before[name], name);
  const row = f.row(id); assert.deepEqual([row.pve_conn, row.pve_vmid, row.pve_available, row.pve_machine_uuid, row.pve_power_status, row.pve_power_error], [2, 150, 1, uuid, 'running', null]); assert.deepEqual(people(f.store, id), mine);
  assert.deepEqual(after.desktops.filter(value => value.id !== id), before.desktops.filter(value => value.id !== id)); assert.deepEqual(await f.link(id, [2, 150]), { desktopId: id, formerId: null });
  assert.deepEqual((await f.round(2)), []); assert.equal(f.row(id).pve_power_error, null);
  // An off copy beside it: the Host runs where it is.
  f.fakes[0].vms.set(100, { ...f.fakes[1].vms.get(150), status: 'stopped' }); f.tick(61000); await f.refused(() => f.link(id, [1, 100], { confirmOff: true }), 'vm_is_copy');
  // The VM on its own place is its place.
  const [there] = (await f.candidates({ id })).candidates; assert.deepEqual(there.places.map(place => [place.connection, place.current, place.copy]), [[1, undefined, true], [2, true, false]]); assert.equal(there.ready, false);
});

test('V3 and V3-1 by hand: two that changed their numbers go together, but not when the other one is not running there', async t => {
  const f = await machines(t, { hosts: true }), [a, b] = [f.ids(2, 100), f.ids(2, 101)], vms = f.fakes[1].vms, [x, y] = [{ ...vms.get(100) }, { ...vms.get(101) }]; f.online.add(a);
  vms.set(100, { ...y, status: 'stopped' }); vms.set(101, x);
  const told = await f.refused(() => f.link(a, [2, 101]), 'vm_already_registered'); assert.equal(told.details.same, false);
  vms.get(100).status = 'running'; assert.deepEqual(await f.link(a, [2, 101]), { desktopId: a, formerId: null }); assert.deepEqual([f.row(a).pve_vmid, f.row(b).pve_vmid, f.row(b).pve_machine_uuid], [101, 100, machineUuid(2, 101)]);
  // Across two Proxmox servers the other machine is not asked about, so it keeps its place.
  const g = await machines(t, { hosts: true }), own = g.ids(1, 100), other = g.ids(2, 100); g.online.add(own); g.fakes[1].vms.set(100, { ...g.fakes[0].vms.get(100) }); await g.refused(() => g.link(own, [2, 100]), 'vm_already_registered'); assert.ok(other);
});

test('a VM of the second Proxmox as a local PC: its Proxmox is not asked, and only what was confirmed is done', async t => {
  const f = await machines(t, { hosts: true }), id = f.ids(2, 101), token = newToken(); f.store.db.prepare('UPDATE hosts SET token_hash=? WHERE desktop_id=?').run(tokenHash(token), id); f.store.assign('machine-user', id, f.admin);
  f.store.db.prepare("UPDATE desktops SET pve_available=0,pve_power_error='proxmox_machine_uuid_mismatch' WHERE id=?").run(id); assert.equal(f.store.authenticateHost(tokenHash(token)), undefined);
  await f.refused(() => f.back(id, { confirm: undefined }), 'local_pc_confirmation_required'); await f.fakes[1].set('silent'); f.fakes[1].forget();
  const { desktopId } = await f.back(id); assert.equal(f.fakes[1].requests.length, 0); assert.equal(f.store.authenticateHost(tokenHash(token))?.desktop_id, desktopId, 'the Host of a blocked VM comes in again'); assert.equal(people(f.store, desktopId).length, 1);
  assert.equal(f.row(f.ids(1, 101)).kind, 'vm');
});
