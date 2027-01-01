import test from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { addConnection, anyConnection, connectionList, connectionName, connectionStands, desktopConnection, maxConnections, openConnection, removeConnection, renameConnection, saveConnection, sealedConnection, syncKey, tokenKey, useConnection, usedConnections } from '../src/proxmox-connections.mjs';

const code = value => error => error.code === value || error.message === value;
const settings = n => ({ endpoint: `https://pve-${n}.test:8006`, tokenId: 'multitap@pve!token', secret: 'x'.repeat(36), ca: '' });
function fixture(t) {
  const folder = mkdtempSync(join(tmpdir(), 'mt-conn-')), path = join(folder, 'broker.sqlite'), vault = new Vault(randomBytes(32));
  let store = new Store(path); t.after(() => { store.close(); rmSync(folder, { recursive: true, force: true }); });
  const f = { vault, path, get store() { return store; }, again() { store.close(); store = new Store(path); return store; }, version: () => store.db.prepare('PRAGMA user_version').get().user_version,
    add: (n, name = null) => store.transaction(() => addConnection(store, { name, sealed: vault.seal(settings(n)) })), tx: action => store.transaction(() => action(store)) };
  return f;
}

test('one connection is kept as released brokers keep it, and the database stays at their version', t => {
  const f = fixture(t); assert.equal(anyConnection(f.store), false); assert.deepEqual(connectionList(f.store), []);
  assert.equal(f.add(1), 1); assert.equal(f.version(), 19);
  assert.deepEqual(connectionList(f.store), [{ n: 1, name: null, off: false }]);
  assert.equal(f.store.setting('proxmox_connections'), undefined, 'nothing a released broker would not have written');
  assert.deepEqual(f.vault.open(f.store.setting('proxmox')), settings(1)); assert.equal(f.store.setting('proxmox_sync'), '{"state":"unchecked"}');
  f.again(); assert.equal(f.version(), 19); assert.equal(openConnection({ store: f.store, vault: f.vault }, 1).value.endpoint, settings(1).endpoint);
});

test('the second connection gets its own settings and makes the database newer than released brokers', t => {
  const f = fixture(t); f.add(1); const first = f.store.setting('proxmox');
  f.tx(store => renameConnection(store, 1, '본사')); assert.equal(f.version(), 19, 'a name alone changes nothing');
  assert.equal(f.add(2, '지점'), 2); assert.equal(f.version(), 20);
  assert.equal(f.store.setting('proxmox'), first, 'the first one is untouched');
  assert.deepEqual(connectionList(f.store), [{ n: 1, name: '본사', off: false }, { n: 2, name: '지점', off: false }]);
  assert.deepEqual([syncKey(2), tokenKey(2)], ['proxmox_sync:2', 'proxmox_token_status:2']);
  f.again(); assert.equal(f.version(), 20, 'this broker opens it again'); assert.equal(connectionList(f.store).length, 2);
});

test('a second connection that is not saved leaves the version as it was', t => {
  const f = fixture(t); f.add(1);
  assert.throws(() => f.store.transaction(() => { addConnection(f.store, { name: '지점', sealed: 'x' }); throw Error('later'); }), /later/);
  assert.equal(f.version(), 19); assert.equal(connectionList(f.store).length, 1);
});

test('a number is never given again, also not that of the first or of the newest', t => {
  const f = fixture(t); f.add(1, 'a'); f.add(2, 'b'); f.add(3, 'c');
  f.tx(store => removeConnection(store, 3)); assert.equal(f.add(4, 'd'), 4);
  f.tx(store => removeConnection(store, 1)); assert.equal(f.store.setting('proxmox'), undefined); assert.equal(f.store.setting('proxmox_sync'), undefined);
  assert.deepEqual(connectionList(f.store).map(({ n }) => n), [2, 4]); assert.equal(f.add(5, 'a'), 5);
  f.tx(store => removeConnection(store, 2)); f.tx(store => removeConnection(store, 4)); assert.equal(f.version(), 20, 'it stays newer with one left');
  assert.throws(() => f.tx(store => removeConnection(store, 5)), code('proxmox_last_connection'));
  assert.throws(() => f.tx(store => removeConnection(store, 2)), code('proxmox_connection_not_found'));
  // A damaged list: the keys still say which numbers there are.
  f.store.keepSetting('proxmox_connections', 'x'); assert.deepEqual(connectionList(f.store), [{ n: 5, name: null, off: false }]); assert.equal(f.add(6, 'z'), 6);
});

test('a connection with a VM desktop is not removed, one whose number a desktop let go is', t => {
  const f = fixture(t); f.add(1, 'a'); f.add(2, 'b');
  f.store.syncProxmox([{ vmid: 100, node: 'pve', name: 'two', status: 'running' }], 'test', Date.now(), 2);
  const id = f.store.db.prepare('SELECT id FROM desktops').get().id; assert.equal(desktopConnection(f.store, id), 2); assert.equal(desktopConnection(f.store, 'pve-1'), null);
  assert.throws(() => f.tx(store => removeConnection(store, 2)), code('proxmox_connection_in_use')); assert.ok(f.store.setting('proxmox:2'));
  f.store.db.prepare('UPDATE desktops SET pve_vmid=NULL').run(); f.tx(store => removeConnection(store, 2)); assert.equal(connectionList(f.store).length, 1);
});

test('one that is not used is kept, not opened, and says so to nobody but the administrator', t => {
  const f = fixture(t); f.add(1, 'a'); f.add(2, 'b'); const context = { store: f.store, vault: f.vault }, { revision } = openConnection(context, 2);
  assert.equal(connectionStands(f.store, 2, revision), true);
  f.tx(store => useConnection(store, 2, false));
  assert.deepEqual(usedConnections(f.store).map(({ n }) => n), [1]); assert.equal(connectionStands(f.store, 2, revision), false);
  assert.throws(() => openConnection(context, 2), code('proxmox_not_configured')); assert.equal(openConnection(context, 2, { evenOff: true }).revision, revision);
  f.tx(store => renameConnection(store, 2, '지점')); assert.deepEqual(connectionList(f.store)[1], { n: 2, name: '지점', off: true });
  f.tx(store => useConnection(store, 2, true)); assert.equal(openConnection(context, 2).n, 2); assert.equal(connectionList(f.store)[1].name, '지점');
});

test('settings that cannot be opened put only their own connection out of use', t => {
  const f = fixture(t); f.add(1, 'a'); f.store.transaction(() => addConnection(f.store, { name: 'b', sealed: new Vault(randomBytes(32)).seal(settings(2)) })); const context = { store: f.store, vault: f.vault };
  assert.throws(() => openConnection(context, 2), code('proxmox_settings_unreadable')); assert.equal(openConnection(context, 1).n, 1);
  for (const n of [3, 0, -1, 1.5, '1', null, undefined]) assert.throws(() => openConnection(context, n), code('proxmox_not_configured'));
  assert.throws(() => sealedConnection(f.store, undefined), code('invalid_proxmox_connection'), 'no number never means the first');
});

test('new settings begin without what was read with the old ones', t => {
  const f = fixture(t); f.add(1, 'a'); f.add(2, 'b'); f.store.keepSetting(syncKey(2), '{"state":"ok"}'); f.store.keepSetting(tokenKey(2), '{"expiresAt":"x"}'); f.store.silentVmRounds.set(2, 3); f.store.silentVmRounds.set(1, 2);
  f.tx(store => saveConnection(store, 2, f.vault.seal(settings(9)))); assert.equal(f.store.setting(syncKey(2)), '{"state":"unchecked"}'); assert.equal(f.store.setting(tokenKey(2)), '{}');
  assert.equal(f.store.silentVmRounds.get(2), undefined); assert.equal(f.store.silentVmRounds.get(1), 2);
  assert.throws(() => saveConnection(f.store, 2, 'x'), /transaction_required/);
});

test('names: trimmed, one line, forty letters, and each once', t => {
  const f = fixture(t); f.add(1, 'Main'); f.add(2, '지점');
  assert.equal(connectionName('  본사 '), '본사'); assert.equal(connectionName('가'.repeat(40)).length, 40); assert.equal(connectionName('각'.normalize('NFD')), '각');
  for (const bad of ['', '  ', 'a\nb', 'a\u202eb', '가'.repeat(41), null, 5]) assert.throws(() => connectionName(bad), code('invalid_proxmox_name'));
  assert.throws(() => f.add(3, 'main'), code('proxmox_name_taken')); assert.throws(() => f.tx(store => renameConnection(store, 2, 'MAIN')), code('proxmox_name_taken'));
  f.tx(store => renameConnection(store, 1, 'MAIN')); assert.equal(connectionList(f.store)[0].name, 'MAIN');
});

test(`no more than ${maxConnections}`, t => {
  const f = fixture(t); for (let n = 1; n <= maxConnections; n++) f.add(n, 'n' + n);
  assert.throws(() => f.add(99, 'x'), code('proxmox_connections_full')); assert.equal(connectionList(f.store).length, maxConnections); assert.equal(connectionList(f.store).at(-1).n, maxConnections);
});

test('the same VM number on the same node name in two Proxmox servers is two desktops', t => {
  const f = fixture(t); f.add(1, 'a'); f.add(2, 'b'); const uuid = k => `1234567${k}-1234-1234-1234-123456789abc`;
  for (const conn of [1, 2]) f.store.syncProxmox([{ vmid: 100, node: 'pve', name: 'vm' + conn, status: 'running', machineUuid: uuid(conn), tags: 'x' + conn }], 'test', Date.now(), conn);
  const rows = f.store.db.prepare('SELECT id,name,pve_conn,pve_available FROM desktops ORDER BY pve_conn').all(); assert.deepEqual(rows.map(row => ({ ...row })), [{ id: 'pve-100', name: 'vm1', pve_conn: 1, pve_available: 1 }, { id: 'pve-10000000100', name: 'vm2', pve_conn: 2, pve_available: 1 }]);
  rows.forEach((row, index) => f.store.db.prepare("INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,'1.1.124',1)").run('h' + index, row.id, 't' + index, 'PC', uuid(row.pve_conn)));
  assert.deepEqual(f.store.registeredVmTargets(2).map(({ desktopId, conn }) => [desktopId, conn]), [['pve-10000000100', 2]]); assert.equal(f.store.registeredVmTargets().length, 2);
  // What one Proxmox says of its VM 100 changes nothing about the other's.
  const [target] = f.store.registeredVmTargets(2), gone = { node: 'pve', vmid: 100, status: 'unknown', expectedUuid: uuid(2), powerError: 'proxmox_machine_uuid_mismatch' };
  f.store.refreshRegisteredVms(2, [target], [gone], 'test'); const available = () => f.store.db.prepare('SELECT pve_available FROM desktops ORDER BY pve_conn').all().map(row => row.pve_available); assert.deepEqual(available(), [1, 0]);
  assert.equal(JSON.parse(f.store.setting('proxmox_sync')).unavailable, 0); assert.equal(JSON.parse(f.store.setting('proxmox_sync:2')).unavailable, 1);
  assert.throws(() => f.store.refreshRegisteredVms(1, [target], [gone], 'test'), /host_registration_changed/); assert.equal(f.store.observeRegisteredVmAvailability({ ...target, conn: 1 }, gone), false); assert.deepEqual(available(), [1, 0]);
  // Another VM number that only the other Proxmox uses is free here.
  f.store.syncProxmox([{ vmid: 100, node: 'pve', name: 'vm1', status: 'running', machineUuid: uuid(1) }, { vmid: 200, node: 'pve', name: 'x', status: 'running' }], 'test', Date.now(), 1);
  // (A registered one: a row without a Host lets go of its number since 1.3.0.)
  f.store.db.prepare("INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) SELECT 'h9',id,'t9','PC',?,'1.1.124',1 FROM desktops WHERE pve_conn=1 AND pve_vmid=200").run(uuid(9));
  assert.equal(f.store.relocateRegisteredVm({ ...target }, { node: 'pve', vmid: 200 }), 'moved'); assert.equal(f.store.relocateRegisteredVm(f.store.registeredVmTargets(1)[0], { node: 'pve', vmid: 200 }), 'conflict');
});
