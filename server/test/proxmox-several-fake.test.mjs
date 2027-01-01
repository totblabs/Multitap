// The fake servers of helpers/several-proxmox.mjs themselves: what the tests of several Proxmox servers stand on.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { openConnection } from '../src/proxmox-connections.mjs';
import { QuickProxmox, connectAll, machineUuid, severalProxmox } from './helpers/several-proxmox.mjs';

test('the same node and VM ID are another machine in each, every state of a server can be made and ended, and a foreign token is noticed', async t => {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)); t.after(() => store.close());
  const actor = store.addUser({ name: 'operator', role: 'admin', passwordHash: 'fixture' });
  const fakes = await severalProxmox(t, 3, { vmids: [100, 101] }), ids = connectAll(store, vault, fakes, actor), proxmox = new QuickProxmox();
  assert.deepEqual(store.registeredVmTargets().map(({ desktopId, conn, node, vmid }) => [desktopId, conn, node, vmid]).sort(), [1, 2, 3].flatMap(k => [100, 101].map(vmid => [ids(k, vmid), k, 'pve', vmid])).sort());
  const settings = k => openConnection({ store, vault }, k).value;
  for (const k of [1, 2, 3]) {
    const identity = await proxmox.consoleIdentity(settings(k), 100, { node: 'pve', expectedUuid: machineUuid(k, 100) });
    assert.deepEqual(identity, { machineUuid: machineUuid(k, 100), model: 'std' });
    await assert.rejects(proxmox.machineIdentity(settings(k), 100, { node: 'pve', expectedUuid: machineUuid(k % 3 + 1, 100) }), error => error.code === 'proxmox_machine_uuid_mismatch');
  }
  const [, b] = fakes, ask = () => proxmox.call(settings(2), '/version').then(() => 'ok', error => error.code);
  for (const [mode, code] of [['silent', 'proxmox_unreachable'], ['refused', 'proxmox_unreachable'], ['denied', 'proxmox_permission_denied'], ['broken', 'proxmox_request_failed'], ['certificate', 'proxmox_certificate_error']]) {
    await b.set(mode); assert.equal(await ask(), code, mode); await b.set('ok'); assert.equal(await ask(), 'ok', 'after ' + mode);
  }
  await b.set('slow', 100); assert.equal(await ask(), 'ok'); await b.set('ok');
  b.vms.get(100).status = 'stopped';
  const { task, node } = await proxmox.power(settings(2), 100, 'start', { node: 'pve', expectedUuid: machineUuid(2, 100) });
  assert.deepEqual(await proxmox.task(settings(2), node, task), { status: 'stopped', exitStatus: 'OK' }); assert.equal(b.vms.get(100).status, 'running');
  assert.equal(await proxmox.agentPing(settings(2), 'pve', 100), 'up'); b.rights = { 'VM.Audit': 1 }; assert.equal(await proxmox.agentPing(settings(2), 'pve', 100), 'denied');
  assert.deepEqual(fakes.map(fake => fake.strangers.length), [0, 0, 0]);
  await assert.rejects(proxmox.call({ ...settings(2), secret: settings(1).secret }, '/version'), error => error.code === 'proxmox_permission_denied');
  assert.equal(b.strangers.length, 1); b.strangers.length = 0;
});
