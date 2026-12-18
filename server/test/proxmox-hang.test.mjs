// A Proxmox that accepts the connection and does not answer (pveproxy hangs, a
// firewall drops the packets): every call ends only at its 8 s limit. Streaming
// needs no Proxmox, so the desktop list, one desktop and the live channel go
// on with the last known power state, marked stale.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomBytes, randomUUID } from 'node:crypto';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { HttpError } from '../src/errors.mjs';
import { PowerControl } from '../src/power.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

const origin = 'https://proxmox-hang.example';
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const machineUuid = vmid => `12345678-1234-4234-8234-${String(vmid).padStart(12, '0')}`;
const vmids = [710, 711, 712, 713, 714, 715];
// Holds every read until it is let go, as a Proxmox that does not answer.
function adapter() {
  const state = { reads: 0, holding: false, waiting: [], status: 'running', calls: [] };
  const held = signal => state.holding ? new Promise((resolve, reject) => {
    state.waiting.push(resolve);
    signal?.addEventListener('abort', () => reject(new HttpError(502, 'proxmox_unreachable')), { once: true });
  }) : Promise.resolve();
  return Object.assign(state, {
    release() { state.holding = false; for (const resolve of state.waiting.splice(0)) resolve(); },
    async inventory(_config, { targets, signal }) {
      state.reads++;
      const failed = await held(signal).then(() => false, () => true);
      return targets.map(({ node, vmid, expectedUuid }) => failed ? { node, vmid, expectedUuid, status: 'unknown', powerError: 'proxmox_unreachable' }
        : { node, vmid, name: 'VM ' + vmid, status: state.status, machineUuid: expectedUuid });
    },
    async call(_config, path, _method, _body, { signal } = {}) { state.calls.push(path); await held(signal); return { '/vms': { 'VM.Console': 1 } }; },
    async task() { await held(); return { status: 'stopped', exitStatus: 'OK' }; },
    async power() { throw new HttpError(502, 'proxmox_unreachable'); },
  });
}
async function fixture(t, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), proxmox = adapter(), tokens = {};
  for (const name of ['alice', 'admin']) {
    store.addUser({ name, passwordHash: 'isolated-hang-hash', role: name === 'admin' ? 'admin' : 'user' });
    tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, name === 'admin' ? 'admin' : 'client');
  }
  store.syncProxmox(vmids.map(vmid => ({ vmid, status: 'running', name: 'VM ' + vmid, node: 'fixture-node' })), 'fixture');
  for (const vmid of vmids) {
    const code = newToken(); store.issueEnrollment(`pve-${vmid}`, machineUuid(vmid), tokenHash(code), 'fixture');
    store.consumeEnrollment(tokenHash(code), machineUuid(vmid), { hostname: 'fixture-host', version: '1.0.14', tokenHash: tokenHash(newToken()) });
    store.assign('alice', `pve-${vmid}`, 'fixture');
  }
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.example:8006', tokenId: 'fixture@pve!power', secret: 'hang-fixture-secret', ca: '' }), 'fixture');
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, logger: { error: value => assert.fail(value) }, ...options });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = `127.0.0.1:${server.address().port}`, sockets = [];
  t.after(async () => { proxmox.release(); for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const call = async (path, { as = 'alice' } = {}) => {
    const started = performance.now(), response = await fetch(`http://${base}/api/v1${path}`, { headers: { Authorization: 'Bearer ' + tokens[as] }, signal: AbortSignal.timeout(2500) });
    return { status: response.status, body: await response.json(), ms: performance.now() - started };
  };
  const admin = async (path, data) => {
    const response = await fetch(`http://${base}/api/v1/admin${path}`, { method: 'POST', headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin, Origin: origin, 'X-CSRF-Token': vault.csrf(tokens.admin), 'Content-Type': 'application/json' }, body: JSON.stringify(data), signal: AbortSignal.timeout(2500) });
    return { status: response.status, body: await response.json() };
  };
  const watch = () => {
    const ws = new WebSocket(`ws://${base}/api/v1/events`, { headers: { Authorization: 'Bearer ' + tokens.alice, Origin: origin } });
    sockets.push(ws); ws.messages = []; ws.on('message', data => ws.messages.push(JSON.parse(data.toString())));
    ws.ended = null; ws.on('close', (code, reason) => { ws.ended = { code, reason: reason.toString() }; }); ws.on('error', () => {});
    return ws;
  };
  return { store, proxmox, call, admin, watch };
}
function startedTask(store) {
  store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,pve_node,pve_task,submitted_at,guard_until,config_stamp) VALUES(?,?,?,'start','running','fixture-node','UPID:fixture-node:1:2:3:qmstart:710:fixture@pve:',?,?,?)")
    .run(randomUUID(), 'pve-710', store.findUser('alice').id, Date.now(), Date.now() + 30000, createHash('sha256').update(store.setting('proxmox')).digest('hex'));
}

test('The desktop list and one desktop answer with the last known power state while Proxmox does not answer', async t => {
  const f = await fixture(t, { powerOptions: { cacheMs: 10, answerMs: 400 } });
  const first = await f.call('/desktops');
  assert.equal(first.body.desktops.length, 6);
  assert.ok(first.body.desktops.every(desktop => desktop.powerState === 'running' && !desktop.powerStale));
  f.proxmox.holding = true; await delay(30);
  const before = f.proxmox.reads;
  const replies = await Promise.all([f.call('/desktops'), f.call('/desktops'), f.call('/desktops/pve-710')]);
  for (const reply of replies) assert.equal(reply.status, 200);
  assert.equal(f.proxmox.reads, before + 1, 'the readers share one read');
  for (const desktop of [...replies[0].body.desktops, ...replies[1].body.desktops, replies[2].body.desktop ?? replies[2].body]) {
    assert.equal(desktop.powerState, 'running', 'the last known state stays'); assert.equal(desktop.powerStale, true, 'and says that it is old');
  }
  // A read that has been out for longer than that holds nobody again.
  await delay(30);
  const again = await f.call('/desktops');
  assert.ok(again.ms < 300, `answered at once (${again.ms.toFixed(0)} ms)`);
  assert.equal(f.proxmox.reads, before + 1);
  f.proxmox.status = 'stopped'; f.proxmox.release(); await delay(30);
  const after = await f.call('/desktops');
  assert.ok(after.body.desktops.every(desktop => desktop.powerState === 'stopped' && !desktop.powerStale), 'the answer that came late is used');
});

test('The live channel stays open and reports the change while Proxmox does not answer', async t => {
  const f = await fixture(t, { powerOptions: { cacheMs: 10, answerMs: 40 }, vmStateOptions: { syncMs: 20, resourceMs: 20 }, desktopEventOptions: { tickMs: 20, refreshTimeoutMs: 1000 } });
  f.proxmox.holding = true; startedTask(f.store);
  const ws = f.watch();
  for (let i = 0; i < 300 && !ws.messages.length && !ws.ended; i++) await delay(10);
  assert.deepEqual(ws.messages[0], { type: 'desktops.ready' });
  await delay(1500);
  assert.equal(ws.ended, null, 'the channel also carries Host and notice changes, which need no Proxmox');
  f.proxmox.status = 'stopped'; f.proxmox.release();
  for (let i = 0; i < 300 && ws.messages.length < 2; i++) await delay(10);
  assert.equal(ws.messages[1]?.type, 'desktops.changed');
});

test('Readers that meet during one slow read share it; a task that ended during a read is read again', async t => {
  const f = await fixture(t);
  const vault = { open: () => ({}) };
  let reads = 0, release;
  const proxmox = { async inventory(_config, { targets }) { reads++; await new Promise(resolve => { release = resolve; }); return targets.map(({ node, vmid, expectedUuid }) => ({ node, vmid, name: 'VM', status: 'running', machineUuid: expectedUuid })); },
    async task() { return { status: 'stopped', exitStatus: 'OK' }; } };
  const power = new PowerControl({ store: f.store, vault, proxmox, cacheMs: 40 });
  const readers = [power.refresh(), power.refresh(), power.refresh(), power.refresh()];
  await delay(80); release();
  let done = false; const all = Promise.all(readers).then(() => { done = true; });
  await delay(20);
  assert.equal(done, true, 'a read longer than the cache time still answers everyone who waited for it');
  assert.equal(reads, 1); await all;
  await delay(50);
  const running = power.refresh(); await delay(5); assert.equal(reads, 2);
  startedTask(f.store);
  await power.poll(power.active('pve-710'));
  release(); await running;
  const next = power.refresh(); await delay(5);
  assert.equal(reads, 3, 'the read that began before the task ended does not count as its result');
  release(); await next;
});

test('The administrator\'s refresh is answered before the server closes the connection, and says which VMs were not read', async t => {
  const f = await fixture(t, { proxmoxReadMs: 80 });
  f.proxmox.holding = true;
  const reply = await f.admin('/proxmox/sync', {});
  assert.equal(reply.status, 200);
  assert.equal(reply.body.unavailable, 6);
  assert.ok(f.proxmox.calls.includes('/access/permissions?path=%2Fvms'), 'the permission read runs beside the VM read');
});
