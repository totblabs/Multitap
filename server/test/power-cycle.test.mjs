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
  const w = { clock: 1_800_000_000_000, status: 'running', guest: 'frozen', ha: false, refuse: {}, log: [], tasks: new Map(), n: 0, written: () => 5e9, ...over };
  w.began = w.clock;
  w.proxmox = {
    async inventory(_c, { targets }) { return targets.map(t => ({ vmid: t.vmid, node: 'pve', name: 'VM', status: w.status, uptimeSeconds: 5000, machineUuid })); },
    async vmStatus() { return { status: w.status, paused: false, uptimeSeconds: 5000, ...(w.written ? { diskWriteBytes: w.written((w.clock - w.began) / 1000) } : {}) }; },
    async power(_c, vmid, action, { node, expectedUuid, beforeSubmit } = {}) {
      assert.equal(node, 'pve'); assert.equal(expectedUuid, machineUuid);
      if (w.status !== (action === 'start' ? 'stopped' : 'running')) throw new HttpError(409, 'invalid_power_state');
      beforeSubmit?.();
      const refusal = w.refuse[action]?.shift?.();
      if (refusal) throw new HttpError(502, refusal);
      w.log.push(action);
      if (w.lost?.[action]) { w.lost[action]--; if (action === 'stop') w.status = 'stopped'; throw new HttpError(502, 'proxmox_unreachable'); }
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
  const d = { store, vault, uid, power: make(), restartServer() { d.power = make(); } };
  const authorize = () => store.db.prepare('SELECT * FROM desktops WHERE id=?').get(ID);
  d.submit = (action, options) => d.power.submit(authorize, uid, action, options);
  d.row = () => store.db.prepare('SELECT * FROM power_tasks ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get();
  // The broker's own ten seconds, for `seconds`; each(second) may change the VM.
  d.later = async (seconds, each = () => {}) => {
    for (let i = 1; i <= seconds; i++) { w.clock += 1000; each(i); if (i % 10 === 0) await d.power.startLate(); await d.power.poll(d.power.active(ID)); }
  };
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
  assert.ok(seconds >= 80 && seconds <= 95, `${seconds} s`);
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

test('a server restart after the power cut still starts the VM; one before it does not cut the power any more', async () => {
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
  const seconds = await c.follow(420);
  // Five minutes from the first try to start it, right after the power cut.
  assert.ok(seconds >= 380 && seconds <= 388, `${seconds} s`);
  assert.deepEqual([c.row().status, c.row().exit_status, c.power.cycles.size], ['stopped', 'request_rejected', 0]);
});

// A Windows that is only slow to shut down, for instance while it installs
// updates, also fails Proxmox's restart after a minute. Cutting its power then
// could damage it.
test('a Windows that still writes to its disks is not cut off: it may turn itself off and is then started', async () => {
  const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  const seen = new Set();
  const seconds = await d.follow(400, second => { seen.add(d.row().status); if (second === 170) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'start'], 'running', 'OK']);
  assert.ok(seconds >= 171 && seconds <= 178, `${seconds} s`);
  assert.equal(d.store.auditLog().some(e => e.event === 'power_forced'), false);
  assert.deepEqual([d.power.cycles.size, d.power.writes.size], [0, 0]);
});

test('a Windows that goes on writing for five minutes keeps running and the restart fails', async () => {
  const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  const seconds = await d.follow(400);
  assert.ok(seconds >= 300 && seconds <= 302, `${seconds} s`);
  assert.deepEqual([w.log, w.status, d.row().status, d.row().exit_status], [['reboot'], 'running', 'stopped', TIMEOUT]);
  assert.deepEqual([d.power.cycles.size, d.power.writes.size], [0, 0]);
});

test('a Windows that writes nothing is cut off 20 s after the restart failed, also one that stopped writing later', async () => {
  const still = pve({ written: () => 5e9 }), a = desktop(still);
  await a.submit('reboot', { cutPower: true });
  let cut = null;
  await a.follow(400, second => { if (cut === null && still.log.includes('stop')) cut = second; });
  assert.deepEqual([still.log, a.row().exit_status], [['reboot', 'stop', 'start'], 'OK']);
  assert.ok(cut >= 80 && cut <= 84, `cut after ${cut} s`);
  const later = pve({ written: s => 5e9 + Math.min(s, 150) * 400000 }), b = desktop(later);
  await b.submit('reboot', { cutPower: true });
  cut = null;
  await b.follow(400, second => { if (cut === null && later.log.includes('stop')) cut = second; });
  assert.deepEqual([later.log, b.row().exit_status], [['reboot', 'stop', 'start'], 'OK']);
  assert.ok(cut >= 170 && cut <= 196, `cut after ${cut} s`);
});

test('a Windows whose guest agent answers is not cut off, whatever it writes', async () => {
  for (const written of [() => 0, () => 5e9]) {
    const w = pve({ written }), d = desktop(w); let up = true;
    d.power.agentUp = id => { assert.equal(id, ID); return up; };
    await d.submit('reboot', { cutPower: true });
    await d.follow(400, second => { if (second === 120) w.status = 'stopped'; });
    // Still "up" from the last time it was asked: a VM that is off is started all the same.
    assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'start'], 'running', 'OK']);
    const again = pve({ written }), e = desktop(again);
    e.power.agentUp = () => up;
    await e.submit('reboot', { cutPower: true });
    await e.follow(420, second => { if (second === 100) up = false; });
    assert.deepEqual([again.log, e.row().exit_status], [['reboot', 'stop', 'start'], 'OK']);
  }
});

test('a Proxmox that does not tell about the disks while it is asked is not taken for a frozen Windows', async () => {
  const w = pve({ written: () => 5e9 }), d = desktop(w), read = w.proxmox.vmStatus;
  let asked = 0;
  w.proxmox.vmStatus = async () => { if (++asked < 30) throw new HttpError(502, 'proxmox_unreachable'); return read(); };
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, () => { if (w.log.includes('stop')) assert.ok(asked >= 31); });
  assert.deepEqual([w.log, d.row().exit_status], [['reboot', 'stop', 'start'], 'OK']);
});

test('a VM this server stopped more than an hour ago is left as it is', async () => {
  for (const [minutes, log, exit] of [[50, ['reboot', 'stop', 'start'], 'OK'], [70, ['reboot', 'stop'], 'request_rejected']]) {
    const w = pve(), d = desktop(w);
    await d.submit('reboot', { cutPower: true });
    await d.follow(400, () => { if (w.log.at(-1) === 'stop' && !d.again) { d.again = true; d.restartServer(); w.clock += minutes * 60000; } });
    assert.deepEqual([w.log, d.row().exit_status, d.power.active(ID) ?? null], [log, exit, null], `${minutes} minutes`);
  }
});

test('a high-availability stop ends before the VM is off: the start waits for it', async () => {
  const w = pve({ ha: true }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, second => { if (second === 95) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'OK']);
});

test('a Proxmox that does not tell the disk writes: Windows gets four minutes before the cut, and may still turn itself off', async () => {
  for (const written of [null, () => 0, () => null]) {
    const w = pve({ written }), d = desktop(w); let cut = null;
    await d.submit('reboot', { cutPower: true });
    await d.follow(400, second => { if (cut === null && w.log.includes('stop')) cut = second; });
    assert.deepEqual([w.log, d.row().exit_status], [['reboot', 'stop', 'start'], 'OK']);
    assert.ok(cut >= 240 && cut <= 244, `cut after ${cut} s`);
    const slow = pve({ written }), e = desktop(slow);
    await e.submit('reboot', { cutPower: true });
    await e.follow(400, second => { if (second === 200) slow.status = 'stopped'; });
    assert.deepEqual([slow.log, slow.status, e.row().exit_status], [['reboot', 'start'], 'running', 'OK']);
  }
});

test('a server that was away after the power cut tries the start for five minutes from its return', async () => {
  const w = pve({ refuse: { start: ['proxmox_unreachable', 'proxmox_unreachable', 'proxmox_request_failed'] } }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, () => { if (w.log.at(-1) === 'stop' && !d.again) { d.again = true; d.restartServer(); w.clock += 20 * 60000; } });
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'OK']);
});

test('a power cut whose answer is lost is in the audit log once, and the VM is started', async () => {
  const w = pve({ lost: { stop: 1 } }), d = desktop(w);
  const { powerTask } = await d.submit('reboot', { cutPower: true });
  await d.follow();
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'OK']);
  assert.deepEqual(d.store.auditLog().filter(e => e.event === 'power_forced').map(e => e.subject), [`${ID}:${powerTask.id}`]);
  assert.equal(d.power.forced.size, 0);
  // Asked for and not carried out: no cut in the audit log. Windows comes back.
  const back = pve(), b = desktop(back), take = back.proxmox.power; let host = false;
  b.power.hostBack = () => host;
  back.proxmox.power = async (...args) => { if (args[2] !== 'stop') return take(...args); args[3].beforeSubmit(); host = true; throw new HttpError(502, 'proxmox_unreachable'); };
  await b.submit('reboot', { cutPower: true });
  await b.follow();
  assert.deepEqual([back.log, b.row().exit_status, b.store.auditLog().some(e => e.event === 'power_forced')], [['reboot'], TIMEOUT, false]);
  // At the last moment of the five minutes: the task has ended when the VM is seen off.
  const late = pve({ lost: { stop: 1 }, written: s => 5e9 + Math.min(s, 279) * 400000 }), e = desktop(late);
  await e.submit('reboot', { cutPower: true });
  e.power.cycleMs = 303000;
  const read = late.proxmox.power;
  late.proxmox.power = async (...args) => { try { return await read(...args); } finally { if (args[2] === 'stop') late.clock += 8000; } };
  await e.follow();
  assert.deepEqual([late.log, late.status, e.row().exit_status], [['reboot', 'stop'], 'stopped', TIMEOUT]);
  assert.equal(JSON.parse(e.store.setting('vm_late_start'))[ID].off, 'asked');
  await e.later(30);
  assert.equal(e.store.auditLog().filter(x => x.event === 'power_forced').length, 1);
  assert.deepEqual([late.log, late.status, e.row().action, e.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'start', 'OK']);
});

// late-start-v1: Windows still has the request to shut down after the restart failed.
test('a Windows that turns itself off after its restart had failed is started once, also after a restart of the server', async () => {
  for (const [name, cutPower, again] of [['plain', false, false], ['agreed to a cut', true, false], ['server restarted', true, true]]) {
    const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w);
    await d.submit('reboot', { cutPower });
    if (again) d.restartServer();
    await d.follow();
    assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot'], 'running', TIMEOUT], name);
    if (again) d.restartServer();
    await d.later(900, second => { if (second === 605) w.status = 'stopped'; });
    assert.deepEqual([w.log, w.status, d.row().action, d.row().user_id, d.row().exit_status], [['reboot', 'start'], 'running', 'start', d.uid, 'OK'], name);
    assert.deepEqual([d.power.late.size, d.store.setting('vm_late_start')], [0, '{}'], name);
    // Once: what turns it off next is left as it is.
    await d.later(60, second => { if (second === 1) w.status = 'stopped'; });
    assert.deepEqual([w.log, w.status], [['reboot', 'start'], 'stopped'], name);
  }
});

// The natural next step after a failed restart: an administrator stops the hung
// VM in Proxmox, to look into it or to restore a backup.
test('a hung Windows that somebody stops in Proxmox is left off, and so is a VM they started again themselves', async () => {
  const w = pve(), d = desktop(w);
  await d.submit('reboot'); await d.follow();
  await d.later(400, second => { if (second === 300) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.power.late.size], [['reboot'], 'stopped', 0]);
  // Windows was at work, then hung for more than a minute before it was stopped.
  const x = pve({ written: s => 5e9 + Math.min(s, 200) * 400000 }), e = desktop(x);
  await e.submit('reboot'); await e.follow();
  await e.later(400, second => { if (second === 300) x.status = 'stopped'; });
  assert.deepEqual([x.log, x.status, e.power.late.size], [['reboot'], 'stopped', 0]);
  // Started in Proxmox meanwhile (its uptime is younger than the failure).
  const y = pve({ written: s => 5e9 + s * 400000 }), f = desktop(y), read = y.proxmox.vmStatus; let up = 5000;
  y.proxmox.vmStatus = async () => ({ ...await read(), uptimeSeconds: up });
  await f.submit('reboot'); await f.follow();
  await f.later(400, second => { if (second === 100) up = 20; if (second === 300) y.status = 'stopped'; });
  assert.deepEqual([y.log, y.status, f.power.late.size], [['reboot'], 'stopped', 0]);
});

test('one reading without the disk writes does not cut the power of a Windows that was writing', async () => {
  for (const blind of [0, null]) {
    const w = pve({ written: s => s >= 245 && s <= 260 ? blind : 5e9 + s * 400000 }), d = desktop(w);
    await d.submit('reboot', { cutPower: true });
    await d.follow();
    assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot'], 'running', TIMEOUT]);
  }
});

test('a restart nobody follows is read by the server, and its VM is started when Windows turned off late', async () => {
  const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w);
  await d.submit('reboot');
  for (let second = 1; second <= 600; second++) { w.clock += 1000; if (second === 300) w.status = 'stopped'; if (second % 10 === 0) await d.power.startLate(); }
  // The start too is followed to its end without anybody asking (proxmox-silent-v1).
  assert.deepEqual(w.log, ['reboot', 'start']);
  assert.deepEqual([w.status, d.row().action, d.row().exit_status], ['running', 'start', 'OK']);
});

// What an open Console asks when its VM went off (console-relay.mjs): does it come back, or is it off?
test('what turns a VM on again that is off just now is told for as long as that holds, and nothing after a stop', async () => {
  const w = pve({ guest: 'fine' }), d = desktop(w), told = () => d.power.returning(ID);
  assert.equal(told(), null);
  await d.submit('reboot'); assert.equal(told(), 'reboot');
  await d.follow(); assert.equal(told(), 'reboot', 'Proxmox starts the VM after the end of the task');
  w.clock += 20000; assert.equal(told(), null);
  await d.submit('stop'); assert.equal(told(), null); await d.follow(); assert.equal(told(), null);
  await d.submit('start'); assert.equal(told(), 'start'); await d.follow(); w.clock += 20000; assert.equal(told(), null);
  // A Windows that was too slow for its restart turns itself off after all, and this server starts it.
  const slow = pve({ written: s => 5e9 + s * 400000 }), e = desktop(slow);
  await e.submit('reboot'); await e.follow(); await e.later(30);
  slow.status = 'stopped'; assert.equal(e.power.returning(ID), 'reboot');
  await e.later(10); assert.deepEqual([slow.log, e.power.returning(ID)], [['reboot', 'start'], 'start']);
  // One that hung was stopped by a person: known at the server's next look at it.
  const hung = pve(), f = desktop(hung);
  await f.submit('reboot'); await f.follow(); hung.status = 'stopped'; await f.later(10);
  assert.equal(f.power.returning(ID), null);
});

test('what this server holds back for a moment does not use up the tries of a late start', async () => {
  const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w); let held = true;
  await d.submit('reboot'); await d.follow();
  d.power.mutationGuard = () => { if (held) throw new HttpError(409, 'vm_audio_busy'); };
  await d.later(300, second => { if (second === 25) w.status = 'stopped'; if (second === 125) held = false; });
  assert.deepEqual([w.log, w.status, d.power.late.size], [['reboot', 'start'], 'running', 0]);
});

test('a late start whose answer was lost is over once the VM runs: a later shutdown inside Windows is left alone', async () => {
  const w = pve({ written: s => 5e9 + s * 400000, lost: { start: 1 } }), d = desktop(w), take = w.proxmox.power; let host = false;
  d.power.hostBack = () => host;
  w.proxmox.power = async (...args) => { try { return await take(...args); } catch (error) { if (args[2] === 'start' && error.code === 'proxmox_unreachable') w.status = 'running'; throw error; } };
  await d.submit('reboot'); await d.follow();
  await d.later(400, second => { if (second === 25) w.status = 'stopped'; if (second === 100) host = true; if (second === 250) { host = false; w.status = 'stopped'; } });
  assert.deepEqual([w.log, w.status, d.power.late.size], [['reboot', 'start'], 'stopped', 0]);
});

test('the late start ends after half an hour, with a newer power action, five minutes after the Host came back, and for a removed desktop', async () => {
  const failed = async () => { const w = pve({ written: s => 5e9 + s * 400000 }), d = desktop(w); await d.submit('reboot'); await d.follow(); assert.equal(d.power.late.size, 1); return [w, d]; };
  const [w, d] = await failed();
  await d.later(1850, second => { if (second === 1801) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.power.late.size], [['reboot'], 'stopped', 0]);
  // Somebody stops it, in Multitap.
  const [x, e] = await failed();
  e.power.settleMs = 0;
  await e.submit('stop');
  await e.later(120);
  assert.deepEqual([x.log, x.status, e.power.late.size], [['reboot', 'stop'], 'stopped', 0]);
  // The Host answers again: the request may still be carried out, for five minutes.
  for (const [off, log] of [[200, ['reboot', 'start']], [400, ['reboot']]]) {
    const [y, f] = await failed(); let back = true;
    f.power.hostBack = id => { assert.equal(id, ID); return back; };
    await f.later(600, second => { if (second === off) { y.status = 'stopped'; back = false; } });
    assert.deepEqual([y.log, f.power.late.size], [log, 0], `${off} s`);
  }
  // The five minutes count from its first return, also when its channel drops for a moment or this server restarts.
  const [z, h] = await failed(); let second = 0;
  const flapping = () => second < 1500 && second % 290 >= 10;
  h.power.hostBack = flapping;
  await h.later(1600, at => { second = at; if (at === 200) { h.restartServer(); h.power.hostBack = flapping; } if (at === 1500) z.status = 'stopped'; });
  assert.deepEqual([z.log, z.status], [['reboot'], 'stopped']);
  // Host back, then away for a long shutdown that installs updates.
  const [u, i] = await failed(); let there = true;
  i.power.hostBack = () => there;
  await i.later(1500, at => { if (at === 120) there = false; if (at === 1300) u.status = 'stopped'; });
  assert.deepEqual([u.log, u.status], [['reboot', 'start'], 'running']);
  const [, g] = await failed();
  g.store.db.prepare('DELETE FROM power_tasks').run();
  await g.later(10);
  assert.equal(g.power.late.size, 0);
});

test('a late start that Proxmox refuses or does not answer is asked again, five times in all', async () => {
  const written = s => 5e9 + s * 400000, w = pve({ written, refuse: { start: ['proxmox_request_failed', 'proxmox_unreachable'] } }), d = desktop(w);
  await d.submit('reboot'); await d.follow();
  await d.later(200, second => { if (second === 25) w.status = 'stopped'; });
  assert.deepEqual([w.log, w.status, d.row().exit_status, d.power.late.size], [['reboot', 'start'], 'running', 'OK', 0]);
  const never = pve({ written, refuse: { start: Array(99).fill('proxmox_request_failed') } }), e = desktop(never);
  await e.submit('reboot'); await e.follow();
  await e.later(600, second => { if (second === 25) never.status = 'stopped'; });
  assert.deepEqual([never.status, never.refuse.start.length, e.power.late.size], ['stopped', 94, 0]);
});

test('a VM whose start was refused for five minutes after our power cut is started when Proxmox takes it', async () => {
  const w = pve({ refuse: { start: Array(310).fill('proxmox_unreachable') } }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(420);
  assert.deepEqual([w.status, d.row().exit_status], ['stopped', 'request_rejected']);
  w.refuse.start = [];
  await d.later(30);
  assert.deepEqual([w.log, w.status, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'OK']);
});

test('Proxmox settings saved between the power cut and the start do not leave the VM off', async () => {
  const w = pve(), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  await d.follow(400, () => { if (w.log.at(-1) === 'stop' && !d.saved) { d.saved = true; w.status = 'stopped'; d.store.saveSetting('proxmox', d.vault.seal({ ...config, secret: 'another' }), 'fixture'); } });
  assert.deepEqual([d.row().action, d.row().status, w.status], ['reboot', 'unknown', 'stopped']);
  await d.later(30);
  assert.deepEqual([w.log, w.status, d.row().action, d.row().exit_status], [['reboot', 'stop', 'start'], 'running', 'start', 'OK']);
});

test('the running server looks for a late start by itself', async t => {
  let writing = 5e9;
  const w = pve({ clock: Date.now() - 120000, written: () => writing += 4e6 }), d = desktop(w);
  await d.submit('reboot'); await d.follow();
  assert.equal(d.store.setting('vm_late_start').includes(d.row().id), true);
  Object.defineProperty(w, 'clock', { get: () => Date.now() + 3600000 });
  const server = await buildServer({ store: d.store, vault: d.vault, proxmox: w.proxmox, publicOrigin: 'https://late.example', logger: { error: value => assert.fail(value) }, powerOptions: { lateEveryMs: 20 }, vmStateOptions: { schedule: [20] } });
  t.after(async () => { await new Promise(resolve => server.close(resolve)); d.store.close(); });
  await new Promise(resolve => setTimeout(resolve, 100));
  assert.deepEqual(w.log, ['reboot']);
  w.status = 'stopped';
  for (let i = 0; i < 400 && w.log.length < 2; i++) await new Promise(resolve => setTimeout(resolve, 20));
  // The server's own watch carries the start to its end.
  for (let i = 0; i < 400 && d.row().exit_status !== 'OK'; i++) await new Promise(resolve => setTimeout(resolve, 20));
  assert.deepEqual([w.log, w.status, d.row().action, d.row().exit_status], [['reboot', 'start'], 'running', 'start', 'OK']);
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
  const server = await buildServer({ store, vault, proxmox: w.proxmox, publicOrigin: 'https://cycle.example', logger: { error: value => assert.fail(value) }, powerOptions: { cacheMs: 50, quietMs: 100 }, relayOptions: { heartbeatMs: 200 }, vmStateOptions: { lostMs: 200, schedule: [20] } });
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

test('a server that went down between the power cut and the start turns the VM on by itself, with no app connected', async t => {
  // Two minutes ago, so that the steps before the restart of the server are in the past.
  const w = pve({ clock: Date.now() - 120000 }), d = desktop(w);
  await d.submit('reboot', { cutPower: true });
  while (w.log.at(-1) !== 'stop') { w.clock += 1000; await d.power.poll(d.power.active(ID)); }
  assert.equal(d.power.active(ID).action, 'reboot');
  // The new server reads the time itself, so the fake follows it.
  Object.defineProperty(w, 'clock', { get: () => Date.now() + 3600000 });
  const server = await buildServer({ store: d.store, vault: d.vault, proxmox: w.proxmox, publicOrigin: 'https://cycle.example', logger: { error: value => assert.fail(value) }, vmStateOptions: { schedule: [20] } });
  t.after(async () => { await new Promise(resolve => server.close(resolve)); d.store.close(); });
  for (let i = 0; i < 400 && w.log.length < 3; i++) await new Promise(resolve => setTimeout(resolve, 20));
  assert.deepEqual(w.log, ['reboot', 'stop', 'start']);
  for (let i = 0; i < 400 && d.power.active(ID); i++) await new Promise(resolve => setTimeout(resolve, 20));
  assert.deepEqual([w.status, d.row().status, d.row().exit_status], ['running', 'stopped', 'OK']);
});
