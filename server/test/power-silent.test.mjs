// A power command was sent, and then Proxmox (its web service, or the node) stops answering while the desktop is still on that
// node. Its task used to stay under way for as long as Proxmox was silent: a desktop whose Windows was up again took no stream.
// What ends the hold is what the Host says of its Windows, or a limit in time; what stays held is everything that could still
// turn the VM off. No test waits for a limit: the clocks are the test's.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { createServer } from 'node:https';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { PowerControl } from '../src/power.mjs';
import { Proxmox } from '../src/proxmox.mjs';
import { buildServer } from '../src/http.mjs';
import { HttpError } from '../src/errors.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { consoleProofRefusal, streamConsoleProfileProtocol } from '../src/stream-console-profile.mjs';
import { carriable } from '../src/session-carry.mjs';
import { enrollFixtureHosts } from './fixtures/admin-assignment-input.mjs';
import { nodeCertificate } from './fixtures/node-certificate.mjs';

const ID = 'pve-710', MINUTE = 60000, LIMIT = 5 * MINUTE;
const machineUuid = '12345678-1234-4234-8234-123456789abc';
const config = { endpoint: 'https://pve.example:8006', tokenId: 'fixture@pve!power', secret: 'power-silent-secret', ca: '' };
const TIMEOUT = 'VM quit/powerdown failed - got timeout';
const unreachable = () => new HttpError(502, 'proxmox_unreachable');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));

// One VM. silent: every question ends without an answer, as after the eight seconds of a request ('task': only those about a task). holding: none ends at all.
function pve(over = {}) {
  const w = { status: 'running', silent: false, holding: false, waiting: [], sent: [], asked: 0, task: { status: 'running', exitStatus: null }, forgotten: false, uptime: 5000, ...over };
  const answer = async () => {
    if (w.holding) await new Promise(resolve => w.waiting.push(resolve));
    if (w.silent === true) throw unreachable();
  };
  w.release = () => { w.holding = false; for (const resolve of w.waiting.splice(0)) resolve(); };
  w.proxmox = {
    async inventory(_c, { targets }) { return targets.map(t => w.silent === true ? { ...t, status: 'unknown', powerError: 'proxmox_unreachable' } : { ...t, name: 'VM', status: w.status, uptimeSeconds: w.uptime, machineUuid }); },
    async vmStatus() { await answer(); return { status: w.status, paused: false, uptimeSeconds: w.uptime, diskWriteBytes: 5e9 }; },
    async consoleIdentity() { await answer(); return { machineUuid, model: 'std' }; },
    async consoleSnapshot() { await answer(); return { node: 'pve', vmid: 710, machineUuid, model: 'std' }; },
    async power(_c, vmid, action, { beforeSubmit } = {}) {
      await answer(); w.reading?.();
      if (w.status !== (action === 'start' ? 'stopped' : 'running')) throw new HttpError(409, 'invalid_power_state');
      beforeSubmit?.(); w.sent.push(action); w.task = { status: 'running', exitStatus: null };
      return { node: 'pve', task: `UPID:pve:1:2:${w.sent.length}:qm${action}:${vmid}:fixture@pve:` };
    },
    async task() {
      w.asked++; await answer(); if (w.silent) throw unreachable();
      if (w.forgotten) throw Object.assign(new HttpError(502, 'proxmox_request_failed'), { noTask: true });
      return w.task;
    },
  };
  return w;
}
// The power control alone. now: the server's clock, which somebody may set; steady: the one nobody sets.
function control(w, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const uid = store.addUser({ name: 'alice', passwordHash: 'x', role: 'user' });
  store.syncProxmox([{ vmid: 710, status: w.status, name: 'VM 710', node: 'pve', machineUuid }], 'fixture');
  enrollFixtureHosts(store, [ID]); store.assign('alice', ID, 'fixture'); store.saveSetting('proxmox', vault.seal(config), 'fixture');
  const d = { store, uid, w, clock: 1_800_000_000_000, steady: 1000, windows: null };
  const make = () => {
    const power = new PowerControl({ store, vault, proxmox: w.proxmox, now: () => d.clock, steady: () => d.steady, ...options });
    // d.windows: { uptime } as the connected Host says it now, null without a Host. undefined: a Host too old to say it. age: of its report.
    power.hostReport = () => d.windows && { at: d.clock - (d.windows.age ?? 0), cpuPercent: 1, ...(d.windows.uptime === undefined ? {} : { uptimeSeconds: d.windows.uptime }) };
    power.hostBack = () => d.windows !== null;
    return power;
  };
  d.power = make(); d.restartServer = () => { d.power = make(); };
  d.authorize = () => store.db.prepare('SELECT * FROM desktops WHERE id=?').get(ID);
  d.submit = (action, more) => d.power.submit(d.authorize, uid, action, more);
  d.row = () => store.db.prepare('SELECT * FROM power_tasks ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get();
  d.pass = ms => { d.clock += ms; d.steady += ms; if (d.windows?.uptime !== undefined) d.windows.uptime += ms / 1000; };
  d.ask = () => d.power.poll(d.power.active(ID)).catch(error => error);
  // The minutes go by with a question every ten seconds.
  d.wait = async ms => { for (let gone = 0; gone < ms; gone += 10000) { d.pass(10000); await d.ask(); } };
  d.seen = () => { const { powerBusy, powerTask } = d.power.view(ID, uid); return { busy: powerBusy, status: powerTask.status === 'submitted' ? 'running' : powerTask.status, exit: powerTask.exitStatus }; };
  return d;
}
const under = { busy: true, status: 'running', exit: null }, came = { busy: false, status: 'stopped', exit: 'OK' }, unknown = { busy: false, status: 'unknown', exit: null };

test('a start: once the Host is there with a Windows that began after it, the desktop is free for a stream, and no second command goes', async () => {
  const w = pve({ status: 'stopped' }), d = control(w);
  await d.submit('start'); w.silent = true; await d.wait(40000);
  assert.deepEqual(d.seen(), under, 'nothing is known yet');
  d.windows = { uptime: 20 };
  assert.deepEqual(d.seen(), came); assert.equal(d.power.holds(ID), false);
  assert.ok(d.power.active(ID), 'the task itself is not over: Proxmox has not said so');
  await assert.rejects(d.submit('shutdown'), { code: 'proxmox_unreachable' });
  w.silent = false; d.pass(2000); await assert.rejects(d.submit('shutdown'), { code: 'power_in_progress' });
  assert.deepEqual(w.sent, ['start']);
  // What Proxmox says in the end is the result.
  w.status = 'running'; w.task = { status: 'stopped', exitStatus: 'OK' }; d.pass(2000); await d.ask();
  assert.deepEqual([d.row().status, d.row().exit_status, d.row().active], ['stopped', 'OK', 0]);
  d.pass(LIMIT + 10000); await d.power.startLate(); assert.equal(d.power.tracks.size, 0, 'nothing is kept of it');
});

test('the limit ends a task whose Windows is there as done, and no view goes back to waiting for it', async () => {
  const w = pve({ status: 'stopped' }), d = control(w); await d.submit('start'); w.silent = true; await d.wait(40000); d.windows = { uptime: 20 };
  for (let n = 0; n < 30; n++) { await d.wait(10000); assert.deepEqual(d.seen(), came); }
  assert.deepEqual([d.row().status, d.row().exit_status, d.row().active], ['stopped', 'OK', 0]);
});

test('a command that never went out, and one that waited for Proxmox first: only what came after it was sent is its Windows', async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 10 }; d.pass(3600000); d.windows = { uptime: 1800 };
  const power = w.proxmox.power; w.proxmox.power = async () => { throw unreachable(); };
  await assert.rejects(d.submit('reboot'), { code: 'proxmox_unreachable' }); d.windows.uptime = 1700;
  assert.deepEqual(d.seen(), { busy: true, status: 'unknown', exit: null }, 'this Windows began long before');
  d.pass(31000); await d.ask(); assert.deepEqual(d.seen(), unknown);
  // Windows restarted by itself while Proxmox was still asked about the VM: the command reached this one.
  w.proxmox.power = power; w.reading = () => { d.pass(20000); d.windows = { uptime: 10 }; }; await d.submit('reboot'); w.silent = true;
  d.pass(2000); assert.deepEqual(d.seen(), under);
});

test('a restart: a Host that only dialled again, or cannot say since when its Windows runs, frees nothing; the next Windows does', async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 5000 };
  await d.submit('reboot'); w.silent = true;
  assert.deepEqual(d.seen(), under);
  await d.wait(20000); d.windows = null; await d.wait(20000);
  d.windows = { uptime: 5040 }; assert.deepEqual(d.seen(), under, 'the same Windows after a cut of the line: it is about to go down');
  d.windows = { uptime: undefined }; assert.deepEqual(d.seen(), under, 'a Host from before host-resources-v2');
  d.windows = { uptime: 39 }; assert.deepEqual(d.seen(), under, 'began as the command was sent: not surely after it');
  d.windows = { uptime: 20, age: 20000 }; assert.deepEqual(d.seen(), under, 'so did this one, by a report of twenty seconds ago');
  d.windows = { uptime: 20, age: -5000 }; assert.deepEqual(d.seen(), under, 'a report from a time still to come: as old as one can be');
  d.windows = { uptime: 15 }; assert.deepEqual(d.seen(), came);
  // Seen once, it stays so: a line that is cut for a moment says nothing about that Windows.
  d.windows = null; assert.equal(d.power.holds(ID), false);
  assert.ok(d.power.active(ID));
});

test('a Windows that stood still and goes on says too little of its time: it is the one the restart was sent to', async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 90 };
  await d.submit('reboot'); w.silent = true; d.windows = null; await d.wait(3 * MINUTE);
  d.windows = { uptime: 95 }; assert.deepEqual(d.seen(), under, 'the VM stood still for three minutes: 95 seconds look like a start after the command');
  d.windows = { uptime: 30 }; assert.deepEqual(d.seen(), came);
  // Found while it is young also when nobody looks: later its time says no more than that of the one before.
  const quiet = control(pve()); quiet.windows = { uptime: 90 };
  await quiet.submit('reboot'); quiet.w.silent = true; quiet.windows = null; await quiet.wait(40000);
  quiet.windows = { uptime: 12 }; await quiet.power.startLate(); quiet.pass(2 * MINUTE);
  assert.deepEqual(quiet.seen(), came);
});

test('the server\'s clock is set while Proxmox is silent: neither a Windows nor a limit is taken from it', async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 600 };
  await d.submit('reboot'); w.silent = true; await d.wait(20000); d.power.tracks.get(d.row().id).before = null; // (the clocks alone)
  d.clock += 3600000; await d.ask(); assert.deepEqual(d.seen(), under, 'an hour forward: this Windows did not begin within it, and the limit has not passed');
  d.clock -= 7200000; await d.ask(); assert.deepEqual(d.seen(), under, 'an hour back');
  d.windows = { uptime: 5 }; assert.deepEqual(d.seen(), came);
});

for (const action of ['shutdown', 'stop']) test(`${action}: nothing a Host says ends it; after five minutes without an answer its result is unknown`, async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 5000 };
  await d.submit(action); w.silent = true; await d.wait(MINUTE);
  d.windows = { uptime: 10 }; assert.deepEqual(d.seen(), under, 'somebody started it again? the command may still be on its way');
  await d.wait(LIMIT - MINUTE - 10000); assert.deepEqual(d.seen(), under);
  await assert.rejects(d.submit('reboot'), { code: 'proxmox_unreachable' });
  await d.wait(10000); assert.deepEqual(d.seen(), unknown); assert.equal(d.power.active(ID), undefined);
  // Proxmox still says nothing: no command goes, and the person hears why.
  await assert.rejects(d.submit('reboot'), { code: 'power_status_unavailable' }); assert.deepEqual(w.sent, [action]);
});

test('five minutes count from Proxmox\'s last answer, and a task it calls running has no limit', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown');
  await d.wait(20 * MINUTE); assert.deepEqual(d.seen(), under);
  w.silent = true; await d.wait(LIMIT - 10000); assert.deepEqual(d.seen(), under);
  await d.wait(10000); assert.deepEqual(d.seen(), unknown);
});

test('the limit holds when nobody looks at the desktop, for every action and for a Proxmox that refuses', async () => {
  for (const action of ['start', 'shutdown', 'reboot', 'stop']) {
    const w = pve({ status: action === 'start' ? 'stopped' : 'running' }), d = control(w); await d.submit(action);
    w.proxmox.task = async () => { throw new HttpError(502, 'proxmox_permission_denied'); };
    for (let n = 0; n < 31; n++) { d.pass(10000); await d.power.startLate(); }
    assert.deepEqual(d.seen(), unknown, action);
  }
});

test('the old node comes back with the task still at work: it holds again, no second command reaches the VM, and its result counts', async () => {
  for (const look of ['command', 'round']) {
    const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(LIMIT);
    assert.deepEqual(d.seen(), unknown); w.silent = false; d.pass(2000);
    if (look === 'command') await assert.rejects(d.submit('reboot'), { code: 'power_in_progress' }); else await d.power.startLate();
    assert.deepEqual(d.seen(), under, look); assert.equal(d.power.holds(ID), true); assert.deepEqual(w.sent, ['shutdown']);
    w.status = 'stopped'; w.task = { status: 'stopped', exitStatus: 'OK' }; d.pass(2000); await d.ask();
    assert.deepEqual([d.row().status, d.row().exit_status, d.row().active], ['stopped', 'OK', 0], look);
  }
});

test('the old node comes back and the task is over: the command somebody presses now goes', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); const first = d.row().id; w.silent = true; await d.wait(LIMIT);
  // Proxmox tells how the VM is, and still not about the task: it may be at work.
  w.silent = 'task'; d.pass(2000); await assert.rejects(d.submit('reboot'), { code: 'power_status_unavailable' }); assert.deepEqual(w.sent, ['shutdown']);
  w.silent = false; w.task = { status: 'stopped', exitStatus: TIMEOUT }; d.pass(2000);
  await d.submit('reboot'); assert.deepEqual(w.sent, ['shutdown', 'reboot']);
  assert.deepEqual({ ...d.store.db.prepare('SELECT status,exit_status,active FROM power_tasks WHERE id=?').get(first) }, { status: 'stopped', exit_status: TIMEOUT, active: 0 }, 'its result is known after all');
});

test('a server that was restarted asks about the task too, also about one that had been given up', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(4 * MINUTE);
  // How long the server was away only a clock could say that somebody may have set: the limit counts from its start.
  d.restartServer(); d.clock += 3600000; await d.wait(LIMIT - 10000); assert.deepEqual(d.seen(), under);
  await d.wait(10000); assert.deepEqual(d.seen(), unknown);
  d.restartServer(); w.silent = false; d.pass(2000); await d.power.startLate(); assert.deepEqual(d.seen(), under);
});

test('Proxmox answers again and no longer knows the task: its result is unknown, and the next command goes', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(20000); w.silent = false; w.forgotten = true;
  d.pass(2000); await d.ask(); assert.deepEqual(d.seen(), unknown);
  // Asked no more: it was told.
  const asked = w.asked; await d.power.startLate(); assert.equal(w.asked, asked);
  await d.submit('reboot'); assert.deepEqual(w.sent, ['shutdown', 'reboot']);
  // The same after the limit.
  const late = pve(), e = control(late); await e.submit('shutdown'); late.silent = true; await e.wait(LIMIT); late.silent = false; late.forgotten = true;
  await e.power.startLate(); assert.deepEqual(e.seen(), unknown); const times = late.asked; await e.power.startLate(); assert.equal(late.asked, times);
});

// A restart that may cut the power (power-cycle-v1), as far as the cut itself.
async function cut(options) {
  const w = pve(), d = control(w, { quietMs: 5000, ...options }); await d.submit('reboot', { cutPower: true });
  w.task = { status: 'stopped', exitStatus: TIMEOUT };
  for (let n = 0; n < 10 && !w.sent.includes('stop'); n++) { d.pass(10000); await d.ask(); }
  assert.deepEqual(w.sent, ['reboot', 'stop']); return { w, d };
}
test('our own power cut is on its way: no Windows frees the desktop, and a VM it turned off is turned on when Proxmox is back', async () => {
  const { w, d } = await cut(); w.silent = true; await d.wait(20000);
  d.windows = { uptime: 5 }; assert.deepEqual(d.seen(), under, 'the cut may come yet'); d.windows = null;
  await d.wait(LIMIT); assert.deepEqual(d.seen(), unknown);
  await d.wait(20 * MINUTE); w.silent = false; w.status = 'stopped'; w.task = { status: 'stopped', exitStatus: 'OK' };
  await d.power.startLate(); assert.deepEqual(w.sent, ['reboot', 'stop', 'start'], 'Proxmox turned it off for us');
  w.status = 'running'; w.task = { status: 'stopped', exitStatus: 'OK' }; d.pass(2000); await d.ask(); assert.deepEqual([d.row().action, d.row().exit_status], ['reboot', 'OK']);
});

test('what a Host said just before our own power cut says nothing about the start after it', async () => {
  const { w, d } = await cut(); w.status = 'stopped'; w.task = { status: 'stopped', exitStatus: 'OK' }; d.pass(2000); await d.ask(); assert.deepEqual(w.sent, ['reboot', 'stop', 'start']);
  w.silent = true; d.windows = { uptime: 10 }; d.pass(3000); assert.deepEqual(d.seen(), under, 'its line is not known to be cut yet');
  d.windows = null; await d.wait(40000); d.windows = { uptime: 20 }; assert.deepEqual(d.seen(), came);
});

test('a power cut that Proxmox no longer knows: the VM is turned on again if it is off, and left alone after an hour', async () => {
  for (const [away, gone, sent] of [[0, false, 3], [LIMIT, false, 3], [LIMIT, true, 2]]) {
    const { w, d } = await cut(); w.silent = true; if (away) await d.wait(away); if (gone) d.pass(3600000);
    w.silent = false; w.status = 'stopped'; w.forgotten = true;
    for (let n = 0; n < 3; n++) { d.pass(2000); await d.power.startLate(); d.pass(60000); }
    assert.equal(w.sent.length, sent, String([away, gone])); assert.equal(w.sent[2], sent === 3 ? 'start' : undefined);
  }
});

test('a cut whose answer was lost counts as on its way; and nobody is cut off any more once a new Windows was seen or the result is unknown', async () => {
  const w = pve(), d = control(w, { quietMs: 5000 }); await d.submit('reboot', { cutPower: true }); w.task = { status: 'stopped', exitStatus: TIMEOUT };
  const power = w.proxmox.power; w.proxmox.power = async (...args) => { await power(...args); w.silent = true; throw unreachable(); };
  for (let n = 0; n < 10 && !w.silent; n++) { d.pass(10000); await d.ask(); }
  d.pass(20000); d.windows = { uptime: 5 }; assert.deepEqual(d.seen(), under);
  // A new Windows, then a cut of its line while Proxmox says that the first restart had failed.
  const again = pve(), e = control(again, { quietMs: 5000 }); await e.submit('reboot', { cutPower: true }); e.pass(40000);
  e.windows = { uptime: 10 }; assert.deepEqual(e.seen(), came); e.windows = null; again.task = { status: 'stopped', exitStatus: TIMEOUT };
  await e.wait(MINUTE); assert.deepEqual(again.sent, ['reboot']);
  const late = pve(), g = control(late, { quietMs: 5000 }); await g.submit('reboot', { cutPower: true });
  // (Its Windows was already seen to write nothing once: the next look would have cut its power.)
  late.task = { status: 'stopped', exitStatus: TIMEOUT }; g.pass(10000); await g.ask(); late.silent = true; await g.wait(LIMIT); late.silent = false;
  for (let n = 0; n < 10; n++) { g.pass(10000); await g.power.startLate(); } assert.deepEqual(late.sent, ['reboot']);
});

test('a restart that Proxmox still calls running: a Windows that somebody restarted from the inside meanwhile takes no stream yet', async () => {
  const w = pve(), d = control(w); d.windows = { uptime: 3600 }; await d.submit('reboot'); await d.wait(40000); d.windows = { uptime: 10 };
  for (let n = 0; n < 6; n++) { assert.deepEqual(d.seen(), under); await d.wait(10000); }
  w.silent = true; await d.wait(10000); assert.deepEqual(d.seen(), under, 'one question without an answer is no silence');
  await d.wait(10000); assert.deepEqual(d.seen(), came);
});

test('a node that does not answer behind one that does has said nothing about its task', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(LIMIT); w.silent = false; d.pass(2000);
  const task = w.proxmox.task; w.proxmox.task = async () => { throw Object.assign(new HttpError(502, 'proxmox_request_failed'), { proxmoxStatus: 595 }); };
  await assert.rejects(d.submit('reboot'), { code: 'power_status_unavailable' }); assert.deepEqual(w.sent, ['shutdown']);
  w.proxmox.task = task; w.task = { status: 'stopped', exitStatus: 'OK' }; w.status = 'stopped'; d.pass(MINUTE); await d.submit('start'); assert.deepEqual(w.sent, ['shutdown', 'start']);
});

test('a desktop that followed its machine to another VM number is not asked about the task of the old VM', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(LIMIT); w.silent = false; d.pass(2000);
  d.store.db.prepare('UPDATE desktops SET pve_vmid=711 WHERE id=?').run(ID); const asked = w.asked;
  await d.power.startLate(); assert.equal(w.asked, asked); assert.deepEqual(d.seen(), unknown); assert.equal(d.power.givenUp.size, 0);
});

test('the result of a task given up that ended long ago makes nobody wait for the VM', async () => {
  const w = pve(), d = control(w); await d.submit('shutdown'); w.silent = true; await d.wait(LIMIT); d.pass(MINUTE);
  w.silent = false; w.task = { status: 'stopped', exitStatus: 'OK' }; await d.power.observe?.(ID); await d.power.startLate();
  assert.deepEqual([d.row().status, d.row().exit_status], ['stopped', 'OK']);
  assert.equal(d.power.settling(ID, { state: 'running' }), false); assert.equal(d.power.taskState(ID).active, null);
});

test('a cut whose answer was lost is over once the start after it went out: the next Windows takes a stream', async () => {
  const w = pve(), d = control(w, { quietMs: 5000 }); await d.submit('reboot', { cutPower: true }); w.task = { status: 'stopped', exitStatus: TIMEOUT };
  const power = w.proxmox.power; w.proxmox.power = async (...args) => { const r = await power(...args); if (args[2] === 'stop') { w.status = 'stopped'; w.task = { status: 'stopped', exitStatus: TIMEOUT }; throw unreachable(); } return r; };
  for (let n = 0; n < 12 && !w.sent.includes('start'); n++) { d.pass(10000); await d.ask(); }
  assert.deepEqual(w.sent, ['reboot', 'stop', 'start']); w.silent = true; await d.wait(40000); d.windows = { uptime: 20 }; assert.deepEqual(d.seen(), came);
});

test('a VM that somebody turned on after our power cut and off again later stays off when Proxmox is back', async () => {
  for (const answer of [{ status: 'stopped', exitStatus: 'OK' }, { status: 'stopped', exitStatus: 'can\'t lock file' }, null]) {
    const { w, d } = await cut(); w.silent = true; await d.wait(LIMIT); d.pass(MINUTE); d.windows = { uptime: 20 }; await d.power.startLate();
    d.pass(10 * MINUTE); d.windows = null; w.silent = false; w.status = 'stopped'; if (answer) w.task = answer; else w.forgotten = true;
    for (let n = 0; n < 3; n++) { await d.power.startLate(); d.pass(MINUTE); await d.ask(); }
    assert.deepEqual(w.sent, ['reboot', 'stop'], JSON.stringify(answer));
  }
});

test('Proxmox\'s "no such task" is told from a node that does not answer', async t => {
  const made = nodeCertificate('pve.fixture', { address: '127.0.0.1' }); let status = 400;
  const server = createServer({ key: made.key, cert: made.cert }, (_req, res) => { res.writeHead(status, { 'Content-Type': 'application/json' }); res.end(JSON.stringify({ data: null, errors: { upid: 'no such task' } })); });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); t.after(() => { server.closeAllConnections(); server.close(); });
  const proxmox = new Proxmox(), settings = { ...config, endpoint: `https://127.0.0.1:${server.address().port}`, ca: made.cert };
  const ask = () => proxmox.task(settings, 'pve', 'UPID:pve:1:2:3:qmstart:710:fixture@pve:').catch(error => error);
  const gone = await ask(); assert.deepEqual([gone.code, gone.noTask], ['proxmox_request_failed', true]);
  for (status of [595, 500, 403]) assert.equal((await ask()).noTask, undefined, String(status));
});

// --- the whole server ---------------------------------------------------------
const capabilities = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, virtualMonitorControl: true, keyFrameProtocol: 'keyframe-v1', hostResumeProtocol: 'host-resume-v1',
  streamProfileProtocol: streamConsoleProfileProtocol, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };
const streamInfo = { type: 'stream.info', codec: 'h264', width: 1280, height: 720, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } };
async function socket(url, authorization, headers = {}) {
  const ws = new WebSocket(url, { headers: { Authorization: authorization, ...headers }, perMessageDeflate: false }); ws.messages = []; const waiting = new Set();
  ws.on('message', (data, binary) => { ws.messages.push(binary ? data : JSON.parse(data.toString())); for (const look of waiting) look(); }); ws.on('error', () => {});
  ws.json = value => ws.send(JSON.stringify(value));
  // The next message of this type that was not taken yet. (A busy machine gets ten seconds; nothing here waits that long.)
  ws.take = type => new Promise((resolve, reject) => {
    const timer = setTimeout(() => { waiting.delete(look); reject(new Error('no ' + type + ' came')); }, 10000);
    const look = () => { const index = ws.messages.findIndex(value => value.type === type); if (index < 0) return; clearTimeout(timer); waiting.delete(look); resolve(ws.messages.splice(index, 1)[0]); };
    waiting.add(look); look();
  });
  await once(ws, 'open'); return ws;
}
async function fixture(t, w, { powerOptions, ...options } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), token = newToken(), hostToken = newToken(), code = newToken(), clock = { skip: 0 }, sockets = [];
  store.addUser({ name: 'alice', passwordHash: 'isolated-silent-hash', role: 'user' }); store.createSession(store.findUser('alice'), tokenHash(token), Date.now(), 3600000, 'client');
  store.syncProxmox([{ vmid: 710, status: w.status, name: 'VM 710', node: 'pve', machineUuid }], 'fixture'); store.assign('alice', ID);
  store.issueEnrollment(ID, machineUuid, tokenHash(code), 'fixture'); store.consumeEnrollment(tokenHash(code), machineUuid, { hostname: 'fixture', version: '1.1.123', tokenHash: tokenHash(hostToken) });
  store.saveSetting('proxmox', vault.seal(config), 'fixture');
  const server = await buildServer({ store, vault, proxmox: w.proxmox, publicOrigin: 'https://power-silent.example', logger: { error: value => assert.fail(JSON.stringify(value)) },
    // Only the requests of the test ask Proxmox.
    powerOptions: { now: () => Date.now() + clock.skip, steady: () => performance.now() + clock.skip, lateEveryMs: 3600000, ...powerOptions }, vmStateOptions: { sleep: () => new Promise(() => {}) },
    relayOptions: { authorizationMs: 20, heartbeatMs: 60000 }, ...options });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); const base = `127.0.0.1:${server.address().port}`;
  t.after(async () => { w.release(); for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const f = { store, server, relay: server.relay, clock,
    async call(path, data) {
      const response = await fetch(`http://${base}/api/v1${path}`, { method: data === undefined ? 'GET' : 'POST', headers: { Authorization: 'Bearer ' + token, ...(data === undefined ? {} : { 'Content-Type': 'application/json' }) }, body: data === undefined ? undefined : JSON.stringify(data) });
      return { status: response.status, body: await response.json() };
    },
    dial: async (path, authorization, headers) => { const ws = await socket(`ws://${base}${path}`, authorization, headers); sockets.push(ws); return ws; },
    async host(uptimeSeconds, caps = capabilities) {
      const ws = await f.dial('/api/v1/hosts/channel', 'Host ' + hostToken); ws.json({ type: 'host.capabilities', capabilities: caps }); await ws.take('host.capabilities.ack');
      ws.says = async value => { ws.json({ type: 'host.heartbeat', version: '1.1.123', capabilities: caps, resources: { cpuPercent: 1, cpuCount: 4, memoryUsedBytes: 1, memoryTotalBytes: 2, uptimeSeconds: value } }); await ws.take('host.heartbeat.ack'); };
      await ws.says(uptimeSeconds); return ws;
    },
    async connect() { const reply = await f.call(`/desktops/${ID}/connect`, { mode: 'stream', sessionResumeProtocol: 'session-resume-v1' }); assert.equal(reply.status, 200, JSON.stringify(reply.body)); return f.dial('/api/v1/sessions/' + reply.body.sessionId, 'Bearer ' + token); },
    desktop: async () => (await f.call('/desktops')).body.desktops[0], power: action => f.call(`/desktops/${ID}/power`, { action }),
    watch: async () => { const ws = await f.dial('/api/v1/events', 'Bearer ' + token, { Origin: 'https://power-silent.example' }); await ws.take('desktops.ready'); return ws; } };
  return f;
}

test('켜기, then a silent Proxmox: the list says ready, the stream starts, and the one who pressed it hears that it worked', async t => {
  const w = pve({ status: 'stopped' }), f = await fixture(t, w), started = await f.power('start'); assert.equal(started.status, 202);
  w.silent = true; f.clock.skip += 90000;
  const task = `/desktops/${ID}/power/tasks/${started.body.powerTask.id}`, waiting = await f.call(task);
  assert.equal(waiting.status, 200, 'not a failed request: nothing is known yet'); assert.deepEqual([waiting.body.powerTask.status === 'submitted' ? 'running' : waiting.body.powerTask.status, waiting.body.powerBusy, waiting.body.power.state === 'stopped' && !waiting.body.power.stale], ['running', true, false]);
  const host = await f.host(20), desktop = await f.desktop();
  assert.deepEqual([desktop.powerBusy, desktop.powerTask.status, desktop.powerTask.exitStatus, desktop.canConnect, desktop.vmState], [false, 'stopped', 'OK', true, 'ready']);
  const followed = await f.call(task); assert.deepEqual([followed.body.powerTask.status, followed.body.powerTask.exitStatus], ['stopped', 'OK']);
  await f.connect(); await host.take('session.start');
  // Any other reason for which a start is refused is not taken for the power action.
  assert.equal(consoleProofRefusal(f.relay, { desktopId: ID }, 'stream_profile_not_authorized'), 'host_maintenance');
  // What may not be done beside a command that can still be at work.
  assert.equal(f.relay.powerBusy(ID), true); assert.equal(f.relay.hostUpdate.busy(ID, true), true, 'an installer waits for the end of it');
  const second = await f.power('stop'); assert.ok([409, 502, 503].includes(second.status), JSON.stringify(second)); assert.deepEqual(w.sent, ['start']);
});

test('다시 시작, then a silent Proxmox: the Windows that is about to go down takes no stream, the next one takes it, its monitors and a cut line', async t => {
  const w = pve(), f = await fixture(t, w); let host = await f.host(5000);
  assert.equal((await f.power('reboot')).status, 202); w.silent = true;
  const cut = async uptime => { const gone = once(host, 'close'); host.terminate(); await gone; for (let n = 0; n < 500 && f.relay.hosts.has(ID); n++) await delay(10); f.clock.skip += 60000; host = await f.host(uptime); };
  await cut(5060); assert.equal((await f.desktop()).powerBusy, true);
  const refused = await f.connect(); assert.equal((await refused.take('stream.unavailable')).reason, 'power_in_progress'); assert.equal(host.messages.some(value => value.type === 'session.start'), false);
  assert.equal((await f.call(`/desktops/${ID}/display`, { count: 1 })).body.error.code, 'power_in_progress');
  await cut(20); assert.equal((await f.desktop()).powerBusy, false);
  // The number of its monitors, which a connection may ask for first.
  const display = await f.call(`/desktops/${ID}/display`, { count: 1 }); assert.equal(display.status, 202, JSON.stringify(display.body));
  const ask = await host.take('host.display.configure'); host.json({ type: 'host.display.result', operationId: ask.operationId, nonce: ask.nonce, ok: true, count: 1, capabilities });
  for (let n = 0; n < 500 && f.relay.displayBusy.has(ID); n++) await delay(10);
  const client = await f.connect(); await host.take('session.start');
  const picture = Buffer.alloc(64); picture[0] = picture[1] = 1; host.json(streamInfo); await client.take('stream.info'); host.send(picture);
  for (let n = 0; n < 500 && !client.messages.some(Buffer.isBuffer); n++) await delay(10);
  // Its stream is kept over a cut line like any other; while the restart was still to come it would have ended.
  const session = [...f.relay.sessions.values()][0]; assert.equal(carriable(f.relay, session), true, 'and over an update of this server');
  const gone = once(host, 'close'); host.terminate(); await gone; await client.take('session.resuming');
  assert.ok(f.relay.sessions.has(session.id)); assert.ok(session.hostHeld);
  // That the Host left has nothing to do with the restart any more: the card says what it says of any Host that left.
  w.silent = 'task'; f.clock.skip += 60000; const left = await f.desktop(); assert.deepEqual([left.vmState, left.vmStateReason], ['host_lost', 'host_disconnected']);
});

test('a stream that is open when the restart is asked for ends with the Host, as ever', async t => {
  const w = pve(), f = await fixture(t, w), host = await f.host(5000), client = await f.connect(); await host.take('session.start');
  assert.equal((await f.power('reboot')).status, 202); w.silent = true; host.terminate();
  await client.take('session.ended'); assert.equal(f.relay.sessions.size, 0);
});

test('the list of everybody does not wait for the answer about such a task', async t => {
  // Were it waited for, it would be for as long as an answer may take: a minute here.
  const w = pve(), f = await fixture(t, w, { powerOptions: { answerMs: 60000 }, desktopEventOptions: { tickMs: 20, refreshTimeoutMs: 120000 } });
  assert.equal((await f.power('shutdown')).status, 202); f.clock.skip += 5000;
  const task = w.proxmox.task; let held; w.proxmox.task = async () => { w.asked++; await new Promise(resolve => { held = resolve; w.waiting.push(resolve); }); return task(); };
  const live = await f.watch(); for (let n = 0; n < 500 && !held; n++) await delay(10); assert.ok(held, 'Proxmox was asked');
  f.store.updateDesktop?.(ID, {}); f.store.db.prepare("UPDATE desktops SET name='another name' WHERE id=?").run(ID);
  await live.take('desktops.changed');
  // What Proxmox says in the end reaches the list all the same.
  live.messages.length = 0; w.status = 'stopped'; w.task = { status: 'stopped', exitStatus: 'OK' }; w.proxmox.task = task; held(); await live.take('desktops.changed');
  for (let n = 0; n < 500 && f.relay.powerBusy(ID); n++) await delay(10); assert.equal(f.relay.powerBusy(ID), false);
});

test('a Console asked for beside a restart that is over is refused for what stands in its way: Proxmox, not the restart', async t => {
  const w = pve(), f = await fixture(t, w); let host = await f.host(5000); assert.equal((await f.power('reboot')).status, 202); w.silent = true;
  const user = f.store.findUser('alice'), hash = f.store.db.prepare('SELECT token_hash FROM sessions').get().token_hash;
  const open = () => f.relay.console.create(user, hash, ID, { origin: 'https://power-silent.example' }).catch(error => error);
  // (The page tells a Proxmox that does not answer in its own words: console_unavailable.)
  const first = await open(); assert.deepEqual([first.code, first.details], ['console_busy', { reason: 'power', action: 'reboot' }]);
  const gone = once(host, 'close'); host.terminate(); await gone; for (let n = 0; n < 500 && f.relay.hosts.has(ID); n++) await delay(10); f.clock.skip += 60000; host = await f.host(20);
  assert.equal(f.relay.powerAction(ID), null); const second = await open(); assert.equal(second.code, 'console_unavailable');
});

test('Windows signs in by itself while Proxmox is silent: the card says that, not that somebody has to sign in at the Console', async t => {
  const w = pve({ silent: true }), f = await fixture(t, w); await f.host(20, { service: true, interactiveSession: false, streaming: false, virtualDisplayReady: false });
  const desktop = await f.desktop(); assert.deepEqual([desktop.powerState, desktop.powerError], ['unknown', 'proxmox_unreachable']);
  assert.deepEqual([desktop.vmState, desktop.vmStateReason], ['preparing', 'windows_login']);
});
