// power-cycle-v1: a restart of a frozen Windows. Proxmox only asks Windows to
// shut down, so the fake below does what Proxmox does (qemu-server vm_reboot):
// a guest that takes no request leaves the VM running and fails the task.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { PowerControl } from '../src/power.mjs';
import { buildServer } from '../src/http.mjs';
import { HttpError } from '../src/errors.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { enrollFixtureHosts } from './fixtures/admin-assignment-input.mjs';

const ID = 'pve-710';
const machineUuid = '12345678-1234-4234-8234-123456789abc';
const config = { endpoint: 'https://pve.example:8006', tokenId: 'fixture@pve!power', secret: 'power-cycle-secret', ca: '' };
const TIMEOUT = 'VM quit/powerdown failed - got timeout';

function pve(over = {}) {
  const w = { clock: 1_800_000_000_000, status: 'running', guest: 'frozen', ha: false, refuse: {}, log: [], tasks: new Map(), n: 0, ...over };
  w.proxmox = {
    async inventory(_c, { targets }) { return targets.map(t => ({ vmid: t.vmid, node: 'pve', name: 'VM', status: w.status, uptimeSeconds: 5000, machineUuid })); },
    async vmStatus() { return { status: w.status, paused: false, uptimeSeconds: 5000 }; },
    async power(_c, vmid, action, { node, expectedUuid, beforeSubmit } = {}) {
      assert.equal(node, 'pve'); assert.equal(expectedUuid, machineUuid);
      if (w.status !== (action === 'start' ? 'stopped' : 'running')) throw new HttpError(409, 'invalid_power_state');
      beforeSubmit?.();
      const refusal = w.refuse[action]?.shift?.();
      if (refusal) throw new HttpError(502, refusal);
      w.log.push(action);
      const type = w.ha && action === 'stop' ? 'hastop' : `qm${action}`;
      const task = `UPID:pve:1:2:${++w.n}:${type}:${vmid}:fixture@pve:`;
      const at = w.clock;
      w.tasks.set(task, action === 'reboot' ? (w.guest === 'frozen' ? { done: at + 60000, exitStatus: w.exit ?? TIMEOUT } : { done: at + 18000, exitStatus: 'OK', run: () => { w.status = 'running'; } })
        : action === 'stop' ? { done: at + 2000, exitStatus: w.stopExit ?? 'OK', run: () => { if (!w.stopExit && !w.ha) w.status = 'stopped'; } }
          : { done: at + 3000, exitStatus: w.startExit ?? 'OK', run: () => { if (!w.startExit) w.status = 'running'; } });
      return { node: 'pve', task };
    },
    async task(_c, _node, task) {
      const t = w.tasks.get(task); assert.ok(t, task);
      if (w.clock < t.done) return { status: 'running', exitStatus: null };
      t.run?.(); t.run = null;
      return { status: 'stopped', exitStatus: t.exitStatus };
    },
  };
  return w;
}
function desktop(w, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const uid = store.addUser({ name: 'alice', passwordHash: 'x', role: 'user' });
  store.syncProxmox([{ vmid: 710, status: 'running', name: 'VM 710', node: 'pve', machineUuid }], 'fixture');
  enrollFixtureHosts(store, [ID]); store.assign('alice', ID, 'fixture'); store.saveSetting('proxmox', vault.seal(config), 'fixture');
  const make = () => new PowerControl({ store, vault, proxmox: w.proxmox, now: () => w.clock, ...options });
  const d = { store, uid, power: make(), restartServer() { d.power = make(); } };
  const authorize = () => store.db.prepare('SELECT * FROM desktops WHERE id=?').get(ID);
  d.submit = (action, options) => d.power.submit(authorize, uid, action, options);
  d.row = () => store.db.prepare('SELECT * FROM power_tasks ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get();
  // Polls once a second as a client does, until the task is over.
  d.follow = async (seconds = 400, each = () => {}) => {
    for (let i = 0; i < seconds; i++) { w.clock += 1000; await d.power.poll(d.power.active(ID)); each(i + 1); if (!d.power.active(ID)) return i + 1; }
    return null;
  };
  return d;
}

test('a frozen Windows: the restart first asks, then cuts the power and starts the VM again, as one task', async () => {
  const w = pve(), d = desktop(w);
  const { powerTask } = await d.submit('reboot', { cutPower: true });
  const shown = new Set();
  const seconds = await d.follow(400, () => { shown.add(d.power.view(ID, d.uid).powerTask.status); });
  assert.deepEqual(w.log, ['reboot', 'stop', 'start']);
  assert.ok(seconds >= 60 && seconds <= 75, `${seconds} s`);
  assert.equal(w.status, 'running');
  const row = d.row();
  assert.deepEqual([row.id, row.action, row.status, row.exit_status, row.active], [powerTask.id, 'reboot', 'stopped', 'OK', 0]);
  assert.equal(d.store.db.prepare('SELECT count(*) AS n FROM power_tasks').get().n, 1);
  assert.deepEqual([...shown], ['running', 'stopped'], 'the client never reads a failure on the way');
  assert.deepEqual(d.store.auditLog().filter(e => e.event === 'power_forced').map(e => e.subject), [`${ID}:${powerTask.id}`]);
  assert.equal(d.power.cycles.size, 0);
});

test('a plain restart never cuts the power: the same failure is told as it is', async () => {
  const w = pve(), d = desktop(w);
  await d.submit('reboot');
  await d.follow();
  assert.deepEqual(w.log, ['reboot']);
  assert.deepEqual([d.row().status, d.row().exit_status], ['stopped', TIMEOUT]);
});

test('a Windows that shuts down when asked keeps its ordinary restart', async () => {
  const w = pve({ guest: 'fine' }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow();
  assert.deepEqual(w.log, ['reboot']);
  assert.equal(d.row().exit_status, 'OK');
  assert.equal(d.power.cycles.size, 0);
});

test('only "did not shut down" leads to a power cut: a locked VM (a backup) and a Host that came back do not', async () => {
  for (const [name, over, back] of [['locked', { exit: 'VM is locked (backup)' }, false], ['lock timeout', { exit: "can't lock file '/var/lock/qemu-server/lock-710.conf' - got timeout" }, false], ['Host back', {}, true]]) {
    const w = pve(over), d = desktop(w); d.power.hostBack = () => back;
    await d.submit('reboot', { cutPower: true });
    await d.follow();
    assert.deepEqual(w.log, ['reboot'], name);
    assert.notEqual(d.row().exit_status, 'OK', name);
  }
});

test('Windows that turned itself off after Proxmox gave up is only started', async () => {
  const w = pve(), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  w.clock += 60500; w.status = 'stopped';
  await d.follow();
  assert.deepEqual(w.log, ['reboot', 'start']);
  assert.deepEqual([w.status, d.row().exit_status], ['running', 'OK']);
});

test('a Proxmox that does not answer between the steps is asked again, and a VM we stopped is not left off', async () => {
  const w = pve({ refuse: { stop: ['proxmox_unreachable', 'proxmox_invalid_response'], start: ['proxmox_unreachable', 'proxmox_request_failed'] } }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow();
  assert.deepEqual(w.log, ['reboot', 'stop', 'start']);
  assert.deepEqual([w.status, d.row().exit_status], ['running', 'OK']);
});

test('a server restart after the power cut still starts the VM; one before it only fails the restart', async () => {
  const w = pve(), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, () => { if (w.log.at(-1) === 'stop' && !d.again) { d.again = true; d.restartServer(); } });
  assert.deepEqual([d.again, w.log, w.status, d.row().exit_status], [true, ['reboot', 'stop', 'start'], 'running', 'OK']);
  const early = pve(), e = desktop(early);
  await e.submit('reboot', { cutPower: true }); e.restartServer();
  await e.follow();
  assert.deepEqual([early.log, early.status, e.row().exit_status], [['reboot'], 'running', TIMEOUT]);
});

test('a step that fails ends the task as failed, with what Proxmox said or after the time limit', async () => {
  const stop = pve({ stopExit: 'stop failed' }), a = desktop(stop);
  await a.submit('reboot', { cutPower: true }); await a.follow();
  assert.deepEqual([stop.log, a.row().exit_status], [['reboot', 'stop'], 'stop failed']);
  const start = pve({ startExit: 'start failed: no vGPU' }), b = desktop(start);
  await b.submit('reboot', { cutPower: true }); await b.follow();
  assert.deepEqual([start.log, b.row().exit_status], [['reboot', 'stop', 'start'], 'start failed: no vGPU']);
  const refused = pve({ refuse: { start: Array(1000).fill('proxmox_request_failed') } }), c = desktop(refused);
  await c.submit('reboot', { cutPower: true });
  const seconds = await c.follow(400);
  assert.ok(seconds >= 300 && seconds <= 302, `${seconds} s`);
  assert.deepEqual([c.row().status, c.row().exit_status, c.power.cycles.size], ['stopped', 'request_rejected', 0]);
});

test('a high-availability stop ends before the VM is off: the start waits for it', async () => {
  const w = pve({ ha: true }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, second => { if (second === 75) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'OK']);
});

test('cutPower belongs to a restart only', async () => {
  const w = pve(), d = desktop(w);
  for (const [action, options] of [['shutdown', { cutPower: true }], ['stop', { cutPower: true }], ['start', { cutPower: true }], ['reboot', { cutPower: 'yes' }], ['power-cycle', {}]]) {
    await assert.rejects(d.submit(action, options), error => error.code === 'invalid_power_action', action);
  }
  assert.deepEqual(w.log, []);
});

test('POST power-cycle: refused while the Host answers, offered and accepted once the desktop reads frozen, gone when the Host is back', async t => {
  const w = pve({ clock: Date.now() }), store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  store.addUser({ name: 'alice', passwordHash: 'x', role: 'user' });
  const token = newToken(), hostToken = newToken(), code = newToken();
  store.createSession(store.findUser('alice'), tokenHash(token), Date.now(), 3600000, 'client');
  store.syncProxmox([{ vmid: 710, status: 'running', name: 'VM 710', node: 'pve', machineUuid }], 'fixture');
  store.issueEnrollment(ID, machineUuid, tokenHash(code), 'fixture');
  store.consumeEnrollment(tokenHash(code), machineUuid, { hostname: 'FROZEN', version: '1.1.81', tokenHash: tokenHash(hostToken) });
  store.assign('alice', ID, 'fixture'); store.saveSetting('proxmox', vault.seal(config), 'fixture');
  const server = await buildServer({ store, vault, proxmox: w.proxmox, publicOrigin: 'https://cycle.example', logger: { error: value => assert.fail(value) }, powerOptions: { cacheMs: 50 }, relayOptions: { heartbeatMs: 200 }, vmStateOptions: { lostMs: 200, schedule: [20] } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const sockets = [], base = `http://127.0.0.1:${server.address().port}`;
  t.after(async () => { for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const call = async (path, data) => {
    const response = await fetch(base + '/api/v1' + path, { method: data ? 'POST' : 'GET', headers: { Authorization: 'Bearer ' + token, ...(data ? { 'Content-Type': 'application/json' } : {}) }, body: data && JSON.stringify(data) });
    return { status: response.status, body: await response.json() };
  };
  const host = async () => { const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false }); sockets.push(ws); await once(ws, 'open'); return ws; };
  const listed = async () => (await call('/desktops')).body.desktops[0];
  const until = async (check, label) => { for (let i = 0; i < 300; i++) { if (await check()) return; await new Promise(resolve => setTimeout(resolve, 20)); } assert.fail('timeout: ' + label); };
  const refused = async () => { const answer = await call(`/desktops/${ID}/power`, { action: 'power-cycle' }); assert.deepEqual([answer.status, answer.body.error.code], [409, 'invalid_power_state']); };
  const ws = await host();
  await until(async () => (await listed()).host.connected, 'connected');
  assert.equal(Object.hasOwn(await listed(), 'powerCanCycle'), false);
  await refused();
  assert.ok(store.auditLog().some(e => e.event === 'power_refused' && e.subject === `${ID}:power-cycle:invalid_power_state`));
  // Windows freezes: the socket stays open and nothing answers on it.
  ws._socket.pause();
  await until(async () => (await listed()).vmStateReason === 'windows_not_responding', 'frozen');
  assert.equal((await listed()).powerCanCycle, true);
  const accepted = await call(`/desktops/${ID}/power`, { action: 'power-cycle' });
  assert.deepEqual([accepted.status, accepted.body.powerTask.action, accepted.body.powerTask.status], [202, 'reboot', 'submitted']);
  const during = await listed();
  assert.deepEqual([during.vmState, Object.hasOwn(during, 'powerCanCycle')], ['rebooting', false]);
  // The broker's own watch carries the steps; no client asks here.
  const states = [];
  await until(async () => { w.clock += 5000; return w.log.length === 3; }, 'reboot, stop, start');
  await until(async () => { w.clock += 5000; const view = await listed(); states.push(view.vmState); return view.powerTask.status === 'stopped'; }, 'finished');
  assert.deepEqual([w.log, w.status, (await listed()).powerTask.exitStatus], [['reboot', 'stop', 'start'], 'running', 'OK']);
  assert.equal(states.includes('off'), false, states.join());
  await host();
  await until(async () => (await listed()).host.connected, 'back');
  await refused();
  assert.equal(w.log.length, 3);
});
