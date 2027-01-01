// A physical PC that is registered as a local PC stays exactly as it is, whatever happens to the Proxmox servers beside it:
// one is added, checked, switched off and removed. Only a local PC that really is a VM there is ever offered as one.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { existsSync } from 'node:fs';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { tokenHash } from '../src/security.mjs';
import { tellingUuid } from '../src/proxmox.mjs';
import { removeConnection, renameConnection, useConnection } from '../src/proxmox-connections.mjs';
import { dump, localPc, machines, somePc } from './helpers/machines.mjs';

const realPc = 'b7654321-4321-4abc-9def-00112233aabb'; // in no Proxmox: a physical PC
// Every stored row that belongs to a PC, by table: what names the desktop, its Host or the request it came with.
// live: what its connected Host keeps writing (when it was last heard), which is no change of anybody's.
function everyRow(store, pc, live = false) {
  const names = [pc.id, pc.hostId, pc.requestId], rows = Object.entries(dump(store)).map(([table, all]) => [table, all.filter(row => Object.values(row).some(value => typeof value === 'string' && names.some(name => value.includes(name))))
    .map(row => live ? Object.fromEntries(Object.entries(row).filter(([key]) => key !== 'last_seen_at')) : row)]).filter(([, all]) => all.length);
  return Object.fromEntries(rows);
}
const tables = ['assignments', 'audit_events', 'desktops', 'host_diagnostics', 'host_requests', 'hosts', 'local_pc_approvals', 'pc_wake', 'usage_connections'];

test('a Proxmox is added, read, switched off and removed: every stored row of a physical PC is the same, and its Host token works', async t => {
  const f = await machines(t, { count: 2, connected: 1 }), vm = localPc(f, { name: '가상 PC', hostname: 'VIRTUAL' }), pc = localPc(f, { uuid: realPc, name: '진짜 PC', hostname: 'REAL' }); f.online.add(vm.id).add(pc.id);
  f.fakes[1].vms.get(101).uuid = somePc; const before = everyRow(f.store, pc), same = step => assert.deepEqual(everyRow(f.store, pc), before, step);
  assert.deepEqual(Object.keys(before), tables, 'the PC has a row in every table that can hold one');
  const n = f.add(f.fakes[1], '지점'); f.store.transaction(() => renameConnection(f.store, 1, '본사')); same('added'); await f.round(n); await f.round(1); f.tick(20000); const found = await f.candidates(); same('read');
  assert.deepEqual(found.candidates.map(row => [row.desktopId, row.places.map(place => [place.connection, place.vmid]), row.ready]), [[vm.id, [[n, 101]], true]]); assert.deepEqual(found.unread, []);
  assert.doesNotMatch(JSON.stringify(found), new RegExp([pc.id, '진짜', 'REAL', realPc].join('|')), 'it is in no list'); assert.deepEqual((await f.candidates({ connection: n })).candidates.map(row => row.desktopId), [vm.id]);
  // Asked about by hand, it says that it is nowhere: nothing to link.
  assert.deepEqual((await f.candidates({ id: pc.id })).candidates.map(row => [row.places, row.ready]), [[[], false]]);
  for (const place of [[n, 101], [n, 100], [1, 100]]) await f.refused(() => f.link(pc.id, place, { confirmOff: true, endSessions: true }), 'vm_uuid_mismatch');
  // The other one is linked. That changes nothing for this one either.
  const linked = await f.link(vm.id, [n, 101]); same('the other PC was linked'); await f.back(linked.desktopId); same('and back');
  f.store.transaction(() => useConnection(f.store, n, false)); await f.candidates(); same('switched off'); f.store.transaction(() => useConnection(f.store, n, true)); f.store.transaction(() => removeConnection(f.store, n)); await f.candidates(); same('removed');
  assert.equal(f.store.authenticateHost(tokenHash(pc.token))?.desktop_id, pc.id); assert.equal(f.store.authenticateHost(tokenHash(vm.token))?.hostname, 'VIRTUAL');
});

// What mainboards report when nobody wrote a UUID into them. Two machines with the same one are not the same machine.
const placeholders = ['00000000-0000-0000-0000-000000000000', 'ffffffff-ffff-ffff-ffff-ffffffffffff', '11111111-1111-1111-1111-111111111111', '03000200-0400-0500-0006-000700080009',
  '00020003-0004-0005-0006-000700080009', '12345678-1234-5678-90ab-cddeefaabbcc', '4c4c4544-0000-2010-8020-80c04f202020'];
test('a physical PC whose board reports no UUID, zeros or the sample every board of that kind has is never a VM, also when a VM reports the same', async t => {
  for (const uuid of placeholders) await t.test(uuid, async t => {
    const f = await machines(t, { count: 2 }), pc = localPc(f, { uuid, name: '진짜 PC' }); f.online.add(pc.id); f.fakes[1].vms.get(100).uuid = uuid.toUpperCase(); f.fakes[1].vms.get(101).uuid = uuid; const before = everyRow(f.store, pc);
    assert.equal(tellingUuid(uuid), false); for (const query of [{}, { connection: 2 }]) assert.deepEqual((await f.candidates(query)).candidates, []);
    assert.deepEqual((await f.candidates({ id: pc.id })).candidates.map(row => [row.places, row.ready]), [[[], false]]);
    for (const vmid of [100, 101]) await f.refused(() => f.link(pc.id, [2, vmid], { confirmOff: true }), 'local_pc_uuid_shared'); assert.deepEqual(everyRow(f.store, pc), before);
  });
  // None at all: no such Host is taken in, and a row that has none (by another way) is as little a VM as the others.
  const f = await machines(t, { count: 2 }), pc = localPc(f, { uuid: '', name: '진짜 PC' }); f.online.add(pc.id); f.fakes[1].vms.get(101).uuid = '';
  for (const machine of ['', null, undefined, placeholders[0], placeholders[1]]) await f.refused(async () => f.requests.create({ requestKey: 'k'.repeat(43), hostname: 'REAL', machineUuid: machine, version: '1.1.124' }, 'fixture', true), 'invalid_host_request');
  assert.deepEqual((await f.candidates()).candidates, []); assert.deepEqual((await f.candidates({ id: pc.id })).candidates.map(row => row.places), [[]]); await f.refused(() => f.link(pc.id, [2, 101]), 'local_pc_uuid_shared');
});

// The same with the page's own requests. They belong to the Proxmox connections of the administrator console
// (admin-proxmox.mjs) and the helper of its tests; without them in this tree there is nothing to run.
const helper = new URL('./fixtures/connections-admin.mjs', import.meta.url), missing = existsSync(helper) ? false : 'this tree has no POST /proxmox/connections yet (fixtures/connections-admin.mjs is not here)';
test('the same through the administrator page: add, check, look for local PCs, link, switch off, remove', { skip: missing }, async t => {
  const { several, pasted, until } = await import(helper.href), f = await several(t, { count: 2, connected: 1, hosts: true }), { store, call, server, fakes } = f, people = { admin: store.findUser('admin').id, user: store.findUser('alice').id };
  const vm = localPc({ ...f, ...people }, { name: '가상 PC', hostname: 'VIRTUAL', fetched: true }), pc = localPc({ ...f, ...people }, { uuid: realPc, name: '진짜 PC', hostname: 'REAL', fetched: true }); fakes[1].vms.get(101).uuid = somePc;
  const relay = server.relay, sockets = [], base = `ws://127.0.0.1:${server.address().port}/api/v1/hosts/channel`; t.after(() => { for (const ws of sockets) ws.terminate(); });
  // The signed-in fixture answers for the relay who is connected; these two are really there.
  const channel = async who => { const ws = new WebSocket(base, { headers: { Authorization: 'Host ' + who.token, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false }); sockets.push(ws); ws.on('error', () => {}); await once(ws, 'open', { signal: AbortSignal.timeout(5000) }); f.connected?.add(who.id); return ws; };
  await channel(vm); const host = await channel(pc); await until(() => relay.hosts.has(pc.id) && relay.hosts.has(vm.id));
  const before = everyRow(store, pc, true), same = step => { assert.deepEqual(everyRow(store, pc, true), before, step); assert.equal(host.readyState, WebSocket.OPEN, step + ': its Host was cut'); }; assert.deepEqual(Object.keys(before), tables);
  const nowhere = (answer, step) => assert.doesNotMatch(JSON.stringify(answer), new RegExp([pc.id, realPc].join('|')), step);
  const added = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' })); assert.equal(added.status, 201, JSON.stringify(added.body)); same('added'); const n = added.body.connection;
  const checked = await call(`/proxmox/connections/${n}/sync`, 'POST', {}); assert.equal(checked.status, 200, JSON.stringify(checked.body)); same('checked');
  assert.deepEqual(checked.body.localPcs.map(row => [row.desktopId, row.places.map(place => [place.connection, place.vmid]), row.ready]), [[vm.id, [[n, 101]], true]]); nowhere(checked.body.localPcs, 'the answer of the check');
  const found = await call('/desktops/vm-candidates'); assert.equal(found.status, 200); assert.deepEqual(found.body.candidates.map(row => row.desktopId), [vm.id]); nowhere(found.body, 'the candidates'); same('looked for');
  for (const [place, code] of [[{ connection: n, vmid: 101 }, 'vm_uuid_mismatch'], [{ connection: n, vmid: 100 }, 'vm_uuid_mismatch'], [{ connection: 1, vmid: 100 }, 'vm_already_registered']]) { const all = f.all(), answer = await call(`/desktops/${pc.id}/link-vm`, 'POST', { node: 'pve', ...place, endSessions: true, confirmOff: true }); assert.deepEqual([answer.status, answer.body.error.code], [409, code]); assert.equal(f.all(), all); same('refused'); }
  const entry = async () => (await call('/inventory')).body.proxmoxConnections.find(row => row.connection === n);
  for (const off of [true, false]) { assert.equal((await call(`/proxmox/connections/${n}`, 'PUT', { off })).status, 200); await call('/desktops/vm-candidates'); same(off ? 'switched off' : 'switched on'); }
  const gone = await call(`/proxmox/connections/${n}`, 'DELETE', { revision: (await entry()).revision }); assert.equal(gone.status, 200, JSON.stringify(gone.body)); await call('/desktops/vm-candidates'); same('removed');
  // Its Host comes back with the token it has always had.
  host.terminate(); await until(() => !relay.hosts.has(pc.id)); await channel(pc); await until(() => relay.hosts.has(pc.id)); assert.deepEqual(everyRow(store, pc, true), before);
});
