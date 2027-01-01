// The change of a desktop's id and kind as one transaction (docs/design-multi-proxmox.md, 6.3 and 6.4): every table
// before and after, a failure in the middle, and what refuses it.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { HostRequests } from '../src/host-requests.mjs';
import { HttpError } from '../src/errors.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { addPcDesktop, addVmDesktop, assertDesktopIdle, freeVmDesktopId, joinDesktop, leftPlace } from '../src/desktop-kind.mjs';

const uuid = 'a1234567-89ab-4def-8123-0123456789ab', code = value => error => error instanceof HttpError && error.code === value;
// Every column of this database that names a desktop, and what the change does with it. A new one fails the test below
// until it has an answer here and in desktop-kind.mjs.
const columns = {
  'assignments.desktop_id': 'moved', 'hosts.desktop_id': 'moved', 'host_requests.desktop_id': 'moved', 'usage_connections.desktop_id': 'moved', 'usage_connections.desktop_name': 'as it was then',
  'local_pc_approvals.desktop_id': 'made for a local PC, gone for a VM', 'pc_wake.desktop_id': 'gone: the Host reports it again', 'host_enrollments.desktop_id': 'gone', 'power_tasks.desktop_id': 'gone: results of the old place',
};
function database(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)); t.after(() => store.close());
  const admin = store.addUser({ name: 'move-admin', role: 'admin', passwordHash: 'fake-no-login' }), user = store.addUser({ name: 'move-user', role: 'user', passwordHash: 'fake-no-login' });
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!move', secret: 'fake-no-real-secret' }), admin); store.keepSetting('proxmox_initialized', '1');
  return { store, vault, admin, user };
}
// A registered desktop with a row in every table that can hold one, beside another desktop that must not change.
function filled(f, kind) {
  const { store, vault, admin, user } = f, now = 1_800_000_000_000, id = store.transaction(() => kind === 'pc' ? addPcDesktop(store, 'pc-' + uuid, '회계 PC', now) : addVmDesktop(store, { name: '설계 VM', vmid: 710, node: 'pve-a', now }));
  store.addDesktop({ id: 'pve-5', name: 'Unrelated', vmid: 905 }, admin); store.db.prepare("UPDATE desktops SET pve_node='pve-a',pve_machine_uuid=? WHERE kind='vm' AND id<>'pve-5'").run(uuid);
  store.db.prepare("UPDATE desktops SET description='3층' WHERE id=?").run(id);
  const token = newToken(), hostId = 'host-' + kind, requestId = '00000000-0000-4000-8000-00000000000' + (kind === 'pc' ? 1 : 2);
  for (const [host, desktop, hash, machine] of [[hostId, id, tokenHash(token), uuid], ['host-other', 'pve-5', 'other', 'b7654321-89ab-4def-8123-0123456789ab']]) store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at,last_seen_at) VALUES(?,?,?,?,?,?,?,?)').run(host, desktop, hash, 'WORK-PC', machine, '1.1.124', now, now + 5);
  if (kind === 'pc') {
    store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(id, hostId, uuid, now, admin);
    store.db.prepare("INSERT INTO pc_wake(desktop_id,host_id,adapters,reported_at) VALUES(?,?,'[]',?)").run(id, hostId, now);
  }
  for (const desktop of [id, 'pve-5']) {
    store.assign('move-user', desktop, admin);
    store.updateAssignmentPolicy('move-user', desktop, { clipboardPolicy: { textToRemote: true, textToLocal: true, filesToRemote: true, filesToLocal: false }, devicePolicy: { drives: true, printers: false, usbDevices: true, smartCards: false, serialPorts: false } }, admin);
    store.setFavorite(user, desktop, true); store.markUsed(user, desktop, now + 9); store.setFavorite(admin, desktop, true);
    store.db.prepare("INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at) VALUES(?,?,?,'Then','stream',?,?,?)").run('s-' + desktop, user, desktop, now, now, now);
    store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,active,submitted_at,guard_until,config_stamp) VALUES(?,?,?,'start','stopped',0,?,?,'x')").run('p-' + desktop, desktop, user, now, now);
  }
  store.replaceDesktopGroups(user, [{ name: '업무' }]); store.setDesktopGroup(user, id, store.desktopGroups(user)[0].id);
  store.db.prepare("INSERT INTO host_diagnostics(host_id,received_at,report) VALUES(?,?,'{}')").run(hostId, now); store.db.prepare("INSERT INTO host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,'1.1.124','{}')").run(hostId, now);
  const sealed = vault.seal({ kind: 'host-request-v1', requestId, credentials: { hostId, hostToken: token, desktopId: id } }), key = newToken();
  store.db.prepare("INSERT INTO host_requests(id,key_hash,hostname,machine_uuid,version,status,created_at,expires_at,decided_at,desktop_id,host_id,credentials_sealed,decision_actor) VALUES(?,?,'WORK-PC',?,'1.1.124','approved',?,?,?,?,?,?,?)").run(requestId, tokenHash(key), uuid, now, Date.now() + 600000, now, id, hostId, sealed, admin);
  store.keepSetting('vm_late_start', JSON.stringify({ [id]: { task: 'x', since: 1 }, 'pve-5': { task: 'y', since: 2 } })); store.keepSetting('vm_away', JSON.stringify({ [id]: 1, 'pve-5': 2 }));
  return { id, token, hostId, requestId, key, now };
}
// Every row of every table, by table.
function dump(store) {
  const tables = store.db.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name").all().map(row => row.name);
  return Object.fromEntries(tables.map(name => [name, store.db.prepare(`SELECT * FROM ${name} ORDER BY rowid`).all().map(row => ({ ...row }))]));
}
const change = (f, from, kind) => f.store.transaction(() => {
  const to = kind === 'pc' ? addPcDesktop(f.store, 'pc-00000000-0000-4000-8000-0000000000aa', 'X', 5) : addVmDesktop(f.store, { name: 'X', vmid: 300, node: 'pve-b', now: 5 });
  joinDesktop(f, from, to, { take: true, actor: f.admin, now: 7 }); return to;
});

test('every column that names a desktop is known to the change of kind', t => {
  const { store } = database(t), found = [];
  for (const { name } of store.db.prepare("SELECT name FROM sqlite_master WHERE type='table'").all()) for (const column of store.db.prepare(`PRAGMA table_info(${name})`).all()) if (/desktop/i.test(column.name)) found.push(`${name}.${column.name}`);
  assert.deepEqual(found.sort(), Object.keys(columns).sort());
});
for (const [from, to] of [['pc', 'vm'], ['vm', 'pc']]) test(`${from} to ${to}: every table, before and after`, t => {
  const f = database(t), old = filled(f, from), before = dump(f.store), id = change(f, old.id, to), after = dump(f.store);
  const moved = rows => rows.map(row => row.desktop_id === old.id ? { ...row, desktop_id: id } : row), others = rows => rows.filter(row => row.desktop_id !== old.id);
  const expected = { ...before };
  for (const name of ['assignments', 'hosts', 'usage_connections']) expected[name] = moved(before[name]);
  for (const name of ['pc_wake', 'host_enrollments', 'power_tasks']) expected[name] = others(before[name]);
  expected.local_pc_approvals = to === 'pc' ? [{ desktop_id: id, host_id: old.hostId, machine_uuid: uuid, approved_at: 7, actor: f.admin }] : [];
  const source = before.desktops.find(row => row.id === old.id), made = after.desktops.find(row => row.id === id);
  expected.desktops = [...before.desktops.filter(row => row.id !== old.id), made];
  const { id: _id, former_id, name, description, enabled, created_at, ...place } = made;
  assert.deepEqual({ former_id, name, description, enabled, created_at }, { former_id: old.id, name: source.name, description: '3층', enabled: 1, created_at: source.created_at });
  assert.deepEqual([place.kind, place.pve_vmid, place.pve_node], to === 'vm' ? ['vm', 300, 'pve-b'] : ['pc', null, null]);
  // The approved request the Host has not fetched: the same one, with the new id inside.
  expected.host_requests = moved(before.host_requests).map(row => ({ ...row, credentials_sealed: after.host_requests[0].credentials_sealed }));
  expected.settings = [...before.settings.map(row => ['vm_late_start', 'vm_away'].includes(row.key) ? { ...row, value: JSON.stringify({ 'pve-5': JSON.parse(row.value)['pve-5'] }) } : row), ...(from === 'vm' ? [{ key: 'retired_desktop_ids', value: JSON.stringify([old.id]) }] : [])];
  expected.audit_events = [...before.audit_events, { ...after.audit_events.at(-1), event: 'desktop_kind_changed', actor: f.admin, subject: `${old.id}:${id}` }];
  const byKey = rows => [...rows].sort((a, b) => JSON.stringify(a) < JSON.stringify(b) ? -1 : 1);
  for (const name of Object.keys(after)) assert.deepEqual(byKey(after[name]), byKey(expected[name]), name);
  assert.deepEqual(f.store.db.prepare('PRAGMA foreign_key_check').all(), []);
  // The same token opens the Host's channel as the new desktop, and a Host that had not fetched it yet gets it.
  assert.equal(f.store.authenticateHost(tokenHash(old.token)).desktop_id, id);
  const requests = new HostRequests({ store: f.store, vault: f.vault, proxmox: {} });
  assert.deepEqual(requests.status({ requestId: old.requestId, requestKey: old.key }).credentials, { hostId: old.hostId, hostToken: old.token, desktopId: id });
});
test('a failure at any statement leaves everything as it was', t => {
  for (const [from, to] of [['pc', 'vm'], ['vm', 'pc']]) {
    const f = database(t), old = filled(f, from), before = dump(f.store), prepare = f.store.db.prepare.bind(f.store.db);
    let failAt = 0, done = false, runs = 0;
    while (!done) {
      runs++; let left = ++failAt;
      f.store.db.prepare = sql => { const statement = prepare(sql); if (!/^\s*(INSERT|UPDATE|DELETE)/i.test(sql)) return statement; return { run: (...values) => { if (--left === 0) throw Error('injected'); return statement.run(...values); } }; };
      try { change(f, old.id, to); done = true; } catch (error) { assert.equal(error.message, 'injected'); } finally { delete f.store.db.prepare; }
      if (!done) { assert.deepEqual(dump(f.store), before, `${from} to ${to}, statement ${failAt}`); assert.equal(f.store.db.isTransaction, false); }
    }
    assert.ok(runs > 12, `${runs} statements were reached`);
  }
});
// The same through the approvals themselves: what they do before and after the change belongs to one transaction with it.
test('a failure at any statement of an approval leaves everything as it was', async t => {
  for (const [from, to] of [['pc', 'vm'], ['vm', 'pc']]) {
    const f = database(t), old = filled(f, from), prepare = f.store.db.prepare.bind(f.store.db);
    if (from === 'vm') f.store.db.prepare("UPDATE desktops SET pve_power_error='proxmox_unreachable' WHERE id=?").run(old.id);
    const requests = new HostRequests({ ...f, proxmox: { machineIdentity: async () => { if (to === 'pc') throw new HttpError(502, 'proxmox_unreachable'); return { machineUuid: uuid, name: 'V' }; }, machineIndex: async () => { throw new HttpError(502, 'proxmox_unreachable'); } } });
    const id = requests.create({ requestKey: newToken(), hostname: 'WORK-PC', machineUuid: uuid, version: '1.1.124' }, 'x', true).requestId; await requests.pendingResolved();
    const approve = () => to === 'vm' ? requests.approve(id, { node: 'pve-a', vmid: 300, acknowledgeCode: true, replaceExisting: true, sameDesktopId: old.id }, () => f.admin)
      : requests.approveLocalPc(id, { name: '회계 PC', acknowledgeCode: true, acknowledgeUnlinked: true, desktopId: old.id, replaceExisting: true }, () => f.admin);
    const before = dump(f.store); let failAt = 0, done = false, runs = 0;
    while (!done) {
      runs++; let left = ++failAt;
      f.store.db.prepare = sql => { const statement = prepare(sql); if (!/^\s*(INSERT|UPDATE|DELETE)/i.test(sql)) return statement; return { run: (...values) => { if (--left === 0) throw Error('injected'); return statement.run(...values); } }; };
      try { await approve(); done = true; } catch (error) { assert.equal(error.message, 'injected', error.code); } finally { delete f.store.db.prepare; }
      if (!done) { assert.deepEqual(dump(f.store), before, `${from} to ${to}, statement ${failAt}`); assert.equal(f.store.db.isTransaction, false); }
    }
    assert.ok(runs > 20, `${runs} statements were reached`); assert.equal(f.store.desktopName(old.id), null);
  }
});
test('two desktops of one machine become one: who is on both keeps the permissions there, an administrator’s own marks are no assignment', t => {
  const f = database(t), old = filled(f, 'pc'), { store, admin, user } = f, third = store.addUser({ name: 'move-third', role: 'admin', passwordHash: 'fake-no-login' }), to = 'pve-5';
  const policy = (drives, text) => ({ clipboardPolicy: { textToRemote: text, textToLocal: false, filesToRemote: false, filesToLocal: false }, devicePolicy: { drives, printers: false, usbDevices: false, smartCards: false, serialPorts: false } });
  // move-user is on both. move-third is assigned the old one and only marked the other as a favorite himself; move-admin marked both.
  store.updateAssignmentPolicy('move-user', to, policy(false, false), admin); store.setFavorite(user, to, false); store.markUsed(user, to, old.now + 1);
  store.assign('move-third', old.id, admin); store.updateAssignmentPolicy('move-third', old.id, policy(true, true), admin); store.setFavorite(third, to, true);
  const row = (name, desktop) => ({ ...store.db.prepare('SELECT a.* FROM assignments a JOIN users u ON u.id=a.user_id WHERE u.username=? AND a.desktop_id=?').get(name, desktop) });
  const was = row('move-user', to), gone = row('move-user', old.id), real = row('move-third', old.id);
  assert.equal(row('move-third', to).via_admin, 1); assert.equal(row('move-admin', to).via_admin, 1); assert.notEqual(was.clipboard_permissions, gone.clipboard_permissions);
  store.transaction(() => joinDesktop(f, old.id, to, { actor: admin, now: 7 }));
  assert.deepEqual(row('move-user', to), { ...was, favorite: 1, last_used_at: gone.last_used_at, group_id: gone.group_id }); assert.ok(gone.group_id);
  assert.deepEqual(row('move-third', to), { ...real, desktop_id: to, favorite: 1 }); assert.equal(row('move-admin', to).via_admin, 1);
  // It keeps its name and its own Host; the other Host and its request end.
  assert.deepEqual({ ...store.db.prepare('SELECT name,former_id FROM desktops WHERE id=?').get(to) }, { name: 'Unrelated', former_id: old.id });
  assert.deepEqual(store.db.prepare('SELECT id,desktop_id FROM hosts').all().map(value => ({ ...value })), [{ id: 'host-other', desktop_id: to }]);
  assert.deepEqual({ ...store.db.prepare('SELECT status,credentials_sealed FROM host_requests').get() }, { status: 'rejected', credentials_sealed: null });
  assert.equal(store.db.prepare('SELECT count(*) AS n FROM assignments WHERE desktop_id=?').get(old.id).n, 0); assert.equal(store.db.prepare('SELECT count(*) AS n FROM usage_connections WHERE desktop_id=?').get(to).n, 2);
});
test('which VM row its machine has left, and which ids are free', t => {
  const row = { pve_vmid: 710, pve_available: 1, pve_power_error: null }, at = vmid => [{ node: 'n', vmid }];
  assert.equal(leftPlace(row, null), false, 'nothing is known'); assert.equal(leftPlace(row, at(710)), false); assert.equal(leftPlace(row, [...at(900), ...at(710)]), false, 'a copy beside it');
  assert.equal(leftPlace(row, at(900)), true, 'a complete read shows it elsewhere'); assert.equal(leftPlace(row, []), true, 'or nowhere');
  assert.equal(leftPlace({ ...row, pve_available: 0 }, null), true, 'blocked, also when the cluster cannot be read');
  for (const [error, left] of [['proxmox_vm_not_found', true], ['proxmox_machine_uuid_mismatch', true], ['proxmox_unreachable', false]]) assert.equal(leftPlace({ ...row, pve_power_error: error }, null), left, error);
  const { store } = database(t); assert.equal(freeVmDesktopId(store, 300), 'pve-300');
  store.addDesktop({ id: 'pve-9', name: 'Nine', vmid: 909 }); store.db.prepare("UPDATE desktops SET former_id='pve-300' WHERE id='pve-9'").run();
  assert.equal(freeVmDesktopId(store, 300), 'pve-10000000300', 'the apps still know pve-300 as the desktop pve-9');
});
test('outside a transaction nothing of it runs', t => {
  const f = database(t), old = filled(f, 'pc');
  assert.throws(() => joinDesktop(f, old.id, 'pve-5', { actor: f.admin, now: 7 }), /transaction_required/); assert.throws(() => addVmDesktop(f.store, { name: 'X', vmid: 300, node: 'n', now: 1 }), /transaction_required/);
});
test('a registration that cannot be opened is not handed on: the Host asks again', t => {
  const f = database(t), old = filled(f, 'pc'); f.store.db.prepare("UPDATE host_requests SET credentials_sealed='broken'").run();
  const id = change(f, old.id, 'vm');
  assert.deepEqual({ ...f.store.db.prepare('SELECT status,credentials_sealed,desktop_id FROM host_requests').get() }, { status: 'rejected', credentials_sealed: null, desktop_id: id });
});

// --- what refuses it ---------------------------------------------------------------------------------------------
function quietRelay() {
  const pairs = () => ({ pairs: new Set(), activeTransfers: 0 });
  return { sessions: new Map(), hosts: new Map(), hostAuthenticated: () => false, clipboard: pairs(), drive: pairs(), usb: pairs(), print: pairs(), displayBusy: new Map(), console: { grants: new Map() }, sessionStop: { pending: new Map() }, hostUpdate: { operations: new Map() }, pcPower: { busy: () => false }, accessPending: () => false };
}
test('a desktop in use, with a power action or a Host update under way, stays as it is; what never ended does not hold it for good', t => {
  const f = database(t), old = filled(f, 'vm'), now = Date.now(), vmAudio = { operations: new Map(), uncertain: new Set([old.id]) };
  const idle = relay => assertDesktopIdle({ store: f.store, relay, vmAudio }, old.id, now), update = status => { const relay = quietRelay(); relay.hostUpdate.operations.set(old.id, { status }); return relay; };
  assert.equal(idle(quietRelay()), undefined);
  for (const status of ['dispatched', 'accepted', 'downloading', 'verifying', 'installing']) assert.throws(() => idle(update(status)), code('host_update_in_progress'));
  for (const status of ['waiting', 'unknown', 'completed', 'failed', 'deferred', 'rejected', 'expired']) assert.equal(idle(update(status)), undefined, status);
  // Somebody is connected, or was cut off and is coming back (the session is still held).
  for (const session of [{ desktopId: old.id, mode: 'stream', ws: {} }, { desktopId: old.id, mode: 'stream', ws: null, detached: true }]) { const relay = quietRelay(); relay.sessions.set('s', session); assert.throws(() => idle(relay), code('host_registration_busy')); }
  { const relay = quietRelay(); relay.console.grants.set('c', { desktopId: old.id }); assert.throws(() => idle(relay), code('host_registration_busy')); }
  { const relay = quietRelay(); relay.sessions.set('s', { desktopId: 'pve-5', mode: 'stream', ws: {} }); assert.equal(idle(relay), undefined, 'another desktop'); }
  { const relay = quietRelay(); relay.pcPower.busy = () => true; assert.throws(() => idle(relay), code('power_in_progress')); }
  { const relay = quietRelay(); relay.sessions = null; assert.throws(() => idle(relay), code('host_activity_unavailable')); }
  const task = at => f.store.db.prepare("UPDATE power_tasks SET active=1,status='submitted',submitted_at=? WHERE desktop_id=?").run(at, old.id);
  task(now - 60000); assert.throws(() => idle(quietRelay()), code('power_in_progress')); assert.throws(() => idle(null), code('power_in_progress'));
  task(now - 16 * 60000); assert.equal(idle(quietRelay()), undefined);
});
test('an approval that would change a desktop asks whether it is in use; installing the Host anew does not', async t => {
  const f = database(t), asked = []; let busy = true, heard = 0;
  const proxmox = { machineIdentity: async () => ({ machineUuid: uuid, name: 'V' }) };
  const requests = new HostRequests({ ...f, proxmox, assertIdle: id => { asked.push(id); if (busy) throw new HttpError(409, 'host_registration_busy'); } });
  const ask = () => requests.create({ requestKey: newToken(), hostname: 'WORK-PC', machineUuid: uuid, version: '1.1.124' }, 'x' + ++heard, true).requestId;
  const pc = (await requests.approveLocalPc(ask(), { name: 'PC', acknowledgeCode: true, acknowledgeUnlinked: true }, () => f.admin)).desktopId; f.store.assign('move-user', pc, f.admin);
  const id = ask(), input = { node: 'pve-a', vmid: 300, acknowledgeCode: true, replaceExisting: true, sameDesktopId: pc }, before = dump(f.store);
  await assert.rejects(requests.approve(id, input, () => f.admin), code('host_registration_busy')); assert.deepEqual(asked, [pc]); assert.deepEqual(dump(f.store), before);
  busy = false; assert.equal((await requests.approve(id, input, () => f.admin)).desktopId, 'pve-300');
  asked.length = 0; busy = true;
  assert.equal((await requests.approve(ask(), { node: 'pve-a', vmid: 300, acknowledgeCode: true, replaceExisting: true }, () => f.admin)).desktopId, 'pve-300'); assert.deepEqual(asked, []);
  // A VM that would go on as a local PC is asked about as well.
  f.store.db.prepare('UPDATE desktops SET pve_available=0').run(); proxmox.machineIdentity = proxmox.machineIndex = async () => { throw new HttpError(502, 'proxmox_unreachable'); };
  const back = ask(), asPc = () => requests.approveLocalPc(back, { name: 'PC', acknowledgeCode: true, acknowledgeUnlinked: true, desktopId: 'pve-300', replaceExisting: true }, () => f.admin);
  await requests.pendingResolved(); const still = dump(f.store);
  await assert.rejects(asPc(), code('host_registration_busy')); assert.deepEqual(asked, ['pve-300']); assert.deepEqual(dump(f.store), still);
  busy = false; assert.equal((await asPc()).desktopId, 'pc-' + back);
});

// --- the database stays one that 1.2.135 opens --------------------------------------------------------------------
test('former_id is one added column with an empty default, and the version of the database stays', t => {
  const directory = mkdtempSync(join(tmpdir(), 'multitap-former-')), path = join(directory, 'broker.db'); let store = new Store(path);
  t.after(() => { try { store.close(); } catch { /* closed */ } rmSync(directory, { recursive: true, force: true }); });
  store.addDesktop({ id: 'pve-7', name: 'Seven', vmid: 707 }); store.db.exec('ALTER TABLE desktops DROP COLUMN former_id'); store.close(); // as 1.2.135 leaves it
  store = new Store(path);
  assert.equal(store.db.prepare('PRAGMA user_version').get().user_version, 19);
  const column = store.db.prepare("SELECT \"notnull\" AS required,dflt_value AS value FROM pragma_table_info('desktops') WHERE name='former_id'").get(); assert.deepEqual({ ...column }, { required: 0, value: null });
  assert.equal(store.db.prepare("SELECT former_id FROM desktops WHERE id='pve-7'").get().former_id, null);
});
