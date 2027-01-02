// Power and its readings with several Proxmox servers (docs/design-multi-proxmox.md chapters 7 and 8, tests 1 to 4 of chapter 14).
// The real adapter and PowerControl over real HTTPS, and servers with the same node name and the same VM IDs; every one of them
// fails the test when it is asked with the token of another.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { PowerControl } from '../src/power.mjs';
import { saveConnection, useConnection } from '../src/proxmox-connections.mjs';
import { QuickProxmox, connectAll, enroll, machineUuid, severalProxmox } from './helpers/several-proxmox.mjs';

const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const timed = async work => { const from = performance.now(); const value = await work(); return { value, ms: performance.now() - from }; };
async function until(predicate, what, ms = 8000) { const end = performance.now() + ms; for (;;) { const value = await predicate(); if (value) return value; if (performance.now() > end) assert.fail('did not come: ' + what); await delay(20); } }

// patienceMs: how long a request waits for an answer (8 s in the product). The other times are as short in proportion.
async function world(t, { count = 3, vmids = [100, 101], patienceMs = 1600, status = 'running', ...options } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const actor = store.addUser({ name: 'operator', role: 'admin', passwordHash: 'fixture' });
  const fakes = await severalProxmox(t, count, { vmids, status }); t.after(() => store.close());
  const ids = connectAll(store, vault, fakes, actor), proxmox = new QuickProxmox({ patienceMs });
  const settings = { cacheMs: 100, answerMs: 600, submitMs: 2000, askMs: 300, hushMs: 1800, settleMs: 0, ...options };
  const power = new PowerControl({ store, vault, proxmox, ...settings });
  const row = id => ({ ...store.db.prepare('SELECT * FROM desktops WHERE id=?').get(id) });
  const f = { store, vault, actor, fakes, ids, proxmox, power, row, settings, restarted: more => new PowerControl({ store, vault, proxmox, ...settings, ...more }),
    fake: k => fakes[k - 1], task: id => store.db.prepare('SELECT * FROM power_tasks WHERE desktop_id=? ORDER BY rowid DESC LIMIT 1').get(id),
    view: id => power.view(id, actor, 60000).power,
    submit: (id, action, more) => power.submit(() => row(id), actor, action, more),
    forget: () => { for (const fake of fakes) fake.forget(); },
    // What the servers other than k were asked meanwhile.
    others: k => fakes.filter(fake => fake.k !== k).flatMap(fake => fake.requests.map(seen => fake.k + ' ' + seen.method + ' ' + seen.path)) };
  return f;
}

test('the same node and VM ID in three Proxmox servers: every question and every command goes to the one of the desktop', async t => {
  const f = await world(t);
  for (const fake of f.fakes) for (const [vmid, vm] of fake.vms) { vm.uptime = fake.k * 1000 + vmid; vm.status = vmid === 101 && fake.k === 2 ? 'stopped' : 'running'; }
  await f.power.refresh({ maxAgeMs: 0 });
  for (const k of [1, 2, 3]) {
    assert.deepEqual([...new Set(f.fake(k).requests.map(seen => seen.what))].sort(), ['config', 'status/current']);
    assert.deepEqual(f.fake(k).asked('config').map(seen => seen.vmid).sort(), [100, 101]);
    assert.equal(f.view(f.ids(k, 101)).state, k === 2 ? 'stopped' : 'running');
    assert.equal(f.power.latestSample(f.ids(k, 100), 60000).uptimeSeconds, k * 1000 + 100);
    assert.equal(f.power.view(f.ids(k, 100), f.actor, 60000).resources.uptimeSeconds, k * 1000 + 100);
    assert.equal(f.row(f.ids(k, 100)).pve_tags, JSON.stringify(['from-' + k]));
  }
  for (const k of [2, 3, 1]) {
    const id = f.ids(k, 100), fake = f.fake(k); fake.keepTasks = true;
    f.forget(); await f.submit(id, 'reboot');
    assert.deepEqual(f.others(k), []); assert.equal(fake.asked('status/reboot', 100).length, 1); assert.equal(f.task(id).status, 'submitted');
    const row = f.task(id); fake.tasks.set(row.pve_task, { status: 'stopped', exitstatus: 'OK' });
    f.forget(); await delay(1010); await f.power.poll(f.power.active(id));
    assert.deepEqual(f.others(k), []); assert.deepEqual(fake.requests.map(seen => seen.what), ['task/status']); assert.equal(f.task(id).exit_status, 'OK');
    f.forget(); assert.equal((await f.power.probe(id)).conn, k); assert.deepEqual(f.others(k), []);
    f.forget(); await f.submit(id, 'stop'); await f.power.status(() => f.row(id), f.actor); assert.deepEqual(f.others(k), []); assert.equal(fake.asked('status/stop', 100).length, 1);
  }
});

test('the settings of another connection do not touch a power task, those of its own do', async t => {
  const f = await world(t, { count: 2 }); await f.power.refresh();
  const one = f.ids(1, 100), two = f.ids(2, 100);
  for (const fake of f.fakes) fake.keepTasks = true;
  await f.submit(one, 'reboot'); await f.submit(two, 'reboot');
  // Connection 2 is saved with another day on which its token ends, which seals another text.
  f.store.transaction(() => saveConnection(f.store, 2, f.vault.seal(f.fake(2).settings({ expiresAt: '2030-01-01T00:00:00Z' })))); f.power.forgetConnection(2);
  await delay(1010); f.forget();
  await f.power.poll(f.power.active(one)); await f.power.poll(f.power.active(two));
  assert.deepEqual(f.fake(1).requests.map(seen => seen.what), ['task/status']); assert.equal(f.task(one).status, 'running');
  assert.deepEqual(f.fake(2).requests, []); assert.equal(f.task(two).status, 'unknown');
  f.fake(1).tasks.set(f.task(one).pve_task, { status: 'stopped', exitstatus: 'OK' }); await delay(1010); await f.power.poll(f.power.active(one));
  assert.deepEqual([f.task(one).active, f.task(one).exit_status], [0, 'OK']);
  // The same when this server starts again: what it follows is told apart by the connection, too.
  const next = f.restarted(); f.fake(1).keepTasks = false; await next.refresh(); assert.equal(next.connectionError(1), null); assert.equal(next.connectionError(2), null);
});

// What one connection alone does, to compare with.
async function alone(t) {
  const f = await world(t, { count: 1 }); await f.power.refresh(); f.fake(1).vms.get(101).status = 'stopped'; await f.power.refresh({ maxAgeMs: 0 });
  const list = await timed(() => f.power.refreshSoon({ maxAgeMs: 0 })), start = await timed(() => f.submit(f.ids(1, 101), 'start'));
  return { list: list.ms, start: start.ms };
}
// Whatever is wrong with one of them, wherever it stands: dead from the start.
for (const mode of ['silent', 'refused', 'denied', 'broken', 'certificate', 'slow']) test(`one of three Proxmox servers is ${mode} from the start: the others are read and switched as if it was not there`, async t => {
  const usual = await alone(t);
  for (const dead of [1, 2, 3]) {
    const f = await world(t, { status: 'running' }), living = [1, 2, 3].filter(k => k !== dead), name = `${mode}, ${dead}`;
    for (const k of living) f.fake(k).vms.get(101).status = 'stopped';
    await f.fake(dead).set(mode, 700);
    // Once the first look may take its time, and no longer.
    const first = await timed(() => f.power.refreshSoon());
    assert.ok(first.ms < f.settings.answerMs + 700, `${name}: the first look took ${first.ms} ms`);
    for (const k of living) assert.deepEqual([f.view(f.ids(k, 100)).state, f.view(f.ids(k, 101)).state, f.view(f.ids(k, 100)).error, f.power.connectionError(k)], ['running', 'stopped', null, null], name);
    if (mode !== 'slow') await until(() => f.power.dead(dead), name + ' is known');
    else await until(() => !f.power.reading(dead).round, 'the slow one has answered');
    for (let look = 0; look < 3; look++) {
      const later = await timed(() => f.power.refreshSoon({ maxAgeMs: 0 }));
      assert.ok(later.ms < usual.list + 450, `${name}: a later look took ${later.ms} ms, alone ${usual.list} ms`);
    }
    for (const k of living) {
      const start = await timed(() => f.submit(f.ids(k, 101), 'start'));
      assert.ok(start.ms < usual.start + 450, `${name}: a start took ${start.ms} ms, alone ${usual.start} ms`);
      assert.equal(f.fake(k).asked('status/start', 101).length, 1); assert.equal(f.fake(k).vms.get(101).status, 'running');
      await delay(5); await f.power.refreshConnection(k, { maxAgeMs: 0 }); assert.equal(f.view(f.ids(k, 101)).state, 'running');
    }
    const codes = { silent: 'proxmox_unreachable', refused: 'proxmox_unreachable', denied: 'proxmox_permission_denied', broken: 'proxmox_request_failed', certificate: 'proxmox_certificate_error', slow: null };
    assert.equal(f.power.connectionError(dead), codes[mode]);
    const id = f.ids(dead, 100), command = await timed(() => f.submit(id, 'reboot').then(() => 'sent', error => error.code));
    if (mode === 'slow') { assert.equal(command.value, 'sent'); assert.equal(f.view(id).state, 'running'); continue; } // slow is not dead: it does what it is told
    assert.equal(command.value, 'power_status_unavailable', name); assert.ok(command.ms < 400, `${name}: the refusal took ${command.ms} ms`);
    assert.equal(f.task(id), undefined, 'and nothing was kept of it'); assert.deepEqual(f.fake(dead).asked('status/reboot'), []);
  }
});

test('a Proxmox that falls silent holds one look for a moment, and is there again soon after it answers', async t => {
  const f = await world(t, { count: 2, vmids: [100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111], patienceMs: 1000, hushMs: 1100 }), [a, b] = f.fakes;
  await f.power.refreshSoon(); assert.equal(f.power.dead(2), false);
  await b.set('silent');
  // Somebody looks all the time.
  let held = 0, looks = 0; const from = performance.now();
  await until(async () => { const { ms } = await timed(() => f.power.refreshSoon({ maxAgeMs: 0 })); held += Math.max(0, ms - 150); looks++; return f.power.dead(2); }, 'it is known to be silent');
  const known = performance.now() - from;
  assert.ok(known < 3000, `known after ${known} ms: twelve VMs, four at a time, would take three seconds and more`);
  assert.ok(held < f.settings.answerMs + 700, `all looks together were held for ${held} ms`); assert.ok(looks >= 2);
  // Now only the cheap question goes there, and not more often than that.
  b.forget(); const began = performance.now(); let slowest = 0;
  // The question that was under way when the count began holds the next one back for as long as it waits (patienceMs), longer than fifteen looks.
  for (let look = 0; look < 15 || (!b.requests.length && look < 100); look++) { slowest = Math.max(slowest, (await timed(() => f.power.refreshSoon({ maxAgeMs: 0 }))).ms); await delay(60); }
  assert.ok(slowest < 500, `a look took ${slowest} ms`);
  assert.deepEqual([...new Set(b.requests.map(seen => seen.what))], ['version']);
  assert.ok(b.requests.length <= Math.ceil((performance.now() - began) / f.settings.askMs) + 1, b.requests.length + ' questions');
  assert.equal(f.view(f.ids(2, 100)).state, 'unknown'); assert.equal(f.view(f.ids(1, 100)).state, 'running');
  b.vms.get(100).status = 'stopped'; await b.set('ok');
  const back = await timed(() => until(async () => { await f.power.refreshSoon({ maxAgeMs: 0 }); return f.view(f.ids(2, 100)).state === 'stopped'; }, 'it is read again'));
  assert.ok(back.ms < f.settings.askMs + 1500, `read again after ${back.ms} ms`); assert.equal(f.power.dead(2), false);
  await f.submit(f.ids(2, 100), 'start'); assert.equal(b.vms.get(100).status, 'running'); assert.deepEqual(a.asked('status/start'), []);
});

test('what was known of a Proxmox hours ago is not told to the first one who looks again', async t => {
  let clock = Date.now(); const f = await world(t, { count: 2, patienceMs: 1000, now: () => clock }), id = f.ids(2, 100); await f.fake(2).set('refused'); await f.power.refresh(); assert.equal(f.power.down(2), 'proxmox_unreachable');
  await f.fake(2).set('ok'); clock += 3 * 3600000; assert.equal(f.power.down(2), null);
  await f.power.refreshSoon(); assert.deepEqual([f.view(id).state, f.view(id).stale], ['running', false]);
  await f.fake(2).set('refused'); clock += 60000; await f.power.refresh(); assert.equal(f.power.down(2), 'proxmox_unreachable');
  await f.fake(2).set('ok'); clock += 3 * 3600000; await f.submit(id, 'reboot'); assert.equal(f.fake(2).asked('status/reboot', 100).length, 1);
  // Still silent it is waited for once, like the first time.
  await f.fake(2).set('silent'); clock += 60000; await f.power.refresh(); clock += 3 * 3600000;
  const first = await timed(() => f.power.refreshSoon()), later = await timed(() => f.power.refreshSoon()); assert.ok(first.ms > 400 && first.ms < 1300, first.ms + ' ms'); assert.ok(first.ms + later.ms < 1500, later.ms + ' ms');
});

test('one comes back while another dies, and the settings of a third are saved meanwhile', async t => {
  const f = await world(t, { patienceMs: 700 }), id = k => f.ids(k, 100); await f.fake(1).set('refused'); await f.power.refresh(); assert.equal(f.power.dead(1), true);
  await f.fake(1).set('ok'); await f.fake(2).set('refused');
  f.store.transaction(() => saveConnection(f.store, 3, f.vault.seal(f.fake(3).settings({ expiresAt: '2031-01-01T00:00:00Z' })))); f.power.forgetConnection(3);
  await until(async () => { await f.power.refreshSoon({ maxAgeMs: 0 }); return f.power.dead(2) && !f.power.dead(1) && f.view(id(1)).state === 'running'; }, 'each is as it is');
  assert.deepEqual([1, 2, 3].map(k => f.power.connectionError(k)), [null, 'proxmox_unreachable', null]); assert.equal(f.view(id(3)).state, 'running');
});

test('while a Proxmox is silent it costs no more than its question, whoever asks about its tasks and VMs', async t => {
  const f = await world(t, { count: 2, patienceMs: 700, silentMs: 60000 }), [, b] = f.fakes, id = f.ids(2, 100); await f.power.refresh();
  b.keepTasks = true; await f.submit(id, 'reboot'); await b.set('silent');
  await f.power.refresh({ maxAgeMs: 0 }); assert.equal(f.power.dead(2), true);
  b.forget(); await delay(1010);
  const asked = await timed(() => Promise.allSettled([f.power.poll(f.power.active(id)), f.power.probe(id), f.power.follow(f.power.active(id))]));
  assert.ok(asked.ms < 400, asked.ms + ' ms'); assert.deepEqual(b.requests, []);
  // The task is not given up for that: it holds the desktop until Proxmox says how it ended.
  assert.equal(f.power.holds(id), true); assert.equal(f.task(id).active, 1);
  b.tasks.set(f.task(id).pve_task, { status: 'stopped', exitstatus: 'OK' }); b.vms.get(100).uptime = 1; await b.set('ok');
  await until(async () => { await f.power.refreshSoon({ maxAgeMs: 0 }); return !f.power.dead(2); }, 'it is back');
  await f.power.poll(f.power.active(id)); assert.equal(f.task(id).exit_status, 'OK');
});

test('forty commands to a Proxmox that has just fallen silent leave the seats of the others free', async t => {
  const vmids = Array.from({ length: 40 }, (_, index) => 100 + index), f = await world(t, { count: 2, vmids, patienceMs: 2500, hushMs: 2600 }), [a, b] = f.fakes;
  for (const vmid of vmids) { a.vms.get(vmid).status = 'stopped'; b.vms.get(vmid).status = 'stopped'; }
  await f.power.refresh(); await a.set('silent'); await delay(110);
  const commands = vmids.map(vmid => f.submit(f.ids(1, vmid), 'start').then(() => 'sent', error => error.code));
  await delay(50); assert.equal(f.power.mutations.get(1), 32); assert.equal(f.power.connectionBusy(1), true); assert.equal(f.power.connectionBusy(2), false);
  const start = await timed(() => f.submit(f.ids(2, 100), 'start'));
  assert.ok(start.ms < 1500, `a start in the other one took ${start.ms} ms`); assert.equal(b.vms.get(100).status, 'running');
  const said = await Promise.all(commands); assert.deepEqual([...new Set(said)].sort(), ['power_busy', 'power_status_unavailable']); assert.equal(said.filter(code => code === 'power_busy').length, 8);
  assert.equal(f.power.mutations.size, 0);
  await until(() => f.power.dead(1), 'it is known'); a.forget();
  const again = await timed(() => Promise.all(vmids.map(vmid => f.submit(f.ids(1, vmid), 'start').then(() => 'sent', error => error.code))));
  assert.deepEqual([...new Set(again.value)], ['power_status_unavailable']); assert.ok(again.ms < 800, again.ms + ' ms');
  assert.equal(a.requests.every(seen => seen.what === 'version'), true); assert.ok(a.requests.length <= 3);
});

test('the questions about tasks under way have sixteen seats in each', async t => {
  const vmids = Array.from({ length: 20 }, (_, index) => 100 + index), f = await world(t, { count: 2, vmids, patienceMs: 2000 }), [a, b] = f.fakes; await f.power.refresh();
  a.keepTasks = b.keepTasks = true; for (const vmid of vmids) await f.submit(f.ids(1, vmid), 'reboot'); await f.submit(f.ids(2, 100), 'reboot');
  await a.set('silent'); await delay(1010); b.forget();
  const silent = vmids.map(vmid => f.power.poll(f.power.active(f.ids(1, vmid))).then(() => 'answered', error => error.code)); await delay(20);
  await f.power.poll(f.power.active(f.ids(2, 100))); assert.equal(f.task(f.ids(2, 100)).status, 'running'); assert.equal(b.asked('task/status').length, 1);
  assert.equal((await Promise.all(silent)).filter(code => code === 'power_busy').length, 4);
});

test('a late start waits for nobody in another Proxmox, and not at all in one the desktop has left', async t => {
  const f = await world(t, { count: 2, patienceMs: 1500 }), [a, b] = f.fakes, one = f.ids(1, 100), two = f.ids(2, 100); await f.power.refresh();
  for (const id of [one, two]) { await f.submit(id, 'reboot'); await delay(1010); await f.power.poll(f.power.active(id)); f.power.expectLate(f.task(id), 'off'); }
  a.vms.get(100).status = b.vms.get(100).status = 'stopped'; await a.set('silent'); b.forget();
  assert.equal(f.power.connectionBusy(2), true, 'a start that is to come counts');
  const round = f.power.startLate();
  await until(() => b.asked('status/start', 100).length === 1, 'the start of the one that answers', 1200); await round;
  assert.equal(f.power.late.has(two), false); assert.equal(f.power.late.has(one), true);
  // What is kept across a restart says where the desktop was. Its machine is in the other Proxmox meanwhile (an administrator put it there): off, and it stays off.
  await a.set('ok'); b.vms.set(200, { ...b.vms.get(100), uuid: machineUuid(1, 100), status: 'stopped' });
  f.store.db.prepare('UPDATE desktops SET pve_conn=2,pve_vmid=200 WHERE id=?').run(one); f.forget();
  const next = f.restarted(); assert.equal(next.late.get(one).conn, 1); await next.startLate();
  assert.equal(next.late.size, 0); assert.deepEqual(f.fakes.flatMap(fake => fake.asked('status/start')), []);
});

test('a task given up in one Proxmox is not the business of the one the desktop is in now', async t => {
  const f = await world(t, { count: 2 }), [a, b] = f.fakes, one = f.ids(1, 100), two = f.ids(2, 100); await f.power.refresh(); a.keepTasks = true;
  await f.submit(one, 'stop');
  f.store.db.prepare("UPDATE power_tasks SET action='reboot',status='unknown',active=0 WHERE desktop_id=?").run(one); // our own power cut, whose end nobody knows
  f.store.db.prepare('UPDATE desktops SET pve_vmid=NULL WHERE id=?').run(two); f.store.db.prepare('UPDATE desktops SET pve_conn=2 WHERE id=?').run(one); // the same node and number, over there
  b.vms.get(100).uuid = machineUuid(1, 100); b.vms.get(100).status = 'stopped'; f.forget();
  const next = f.restarted(); assert.equal(next.givenUp.has(one), true); await next.startLate();
  assert.deepEqual([next.givenUp.size, next.late.size], [0, 0]); assert.deepEqual(f.fakes.flatMap(fake => fake.requests), []);
});

test('a connection that is switched off, gone or cannot be opened: nothing is asked, no state is claimed, and the others go on', async t => {
  const f = await world(t), id = k => f.ids(k, 100); await f.power.refresh();
  for (const k of [1, 2, 3]) assert.equal(f.power.view(id(k), f.actor, 60000).canForceStop, true);
  f.store.transaction(() => useConnection(f.store, 2, false)); f.power.forgetConnection(2);
  f.store.transaction(() => saveConnection(f.store, 3, new Vault(randomBytes(32)).seal(f.fake(3).settings()))); f.power.forgetConnection(3);
  f.forget(); await f.power.refresh({ maxAgeMs: 0 }); await f.power.refreshSoon({ maxAgeMs: 0 }); await f.power.startLate();
  const listed = f.power.decorate([1, 2, 3].map(k => ({ id: id(k), kind: 'vm' })), f.actor, { staleMs: 60000 });
  assert.deepEqual([listed[0].powerState, listed[0].powerStale, listed[0].powerError, listed[0].powerCanForceStop], ['running', false, null, true]);
  for (const desktop of listed.slice(1)) assert.deepEqual([desktop.powerState, desktop.powerStale, desktop.powerError, desktop.powerCanForceStop, desktop.resources], ['unknown', true, 'proxmox_not_configured', false, null]);
  assert.deepEqual([1, 2, 3].map(k => f.power.connectionError(k)), [null, 'proxmox_not_configured', 'proxmox_settings_unreadable']);
  assert.equal(f.power.latestSample(id(2), 60000), null);
  for (const k of [2, 3]) { await assert.rejects(f.submit(id(k), 'reboot'), error => error.code === 'power_status_unavailable'); assert.equal(f.task(id(k)), undefined); }
  assert.deepEqual(f.others(1), []);
  await f.submit(id(1), 'reboot'); assert.equal(f.fake(1).asked('status/reboot', 100).length, 1);
  f.store.transaction(() => useConnection(f.store, 2, true)); f.power.forgetConnection(2); await f.power.refresh(); assert.equal(f.view(id(2)).state, 'running');
});

test('a desktop that is put into another Proxmox just before its command is sent is not switched in the old one', async t => {
  const f = await world(t, { count: 2 }), [a, b] = f.fakes, one = f.ids(1, 100); await f.power.refresh();
  // The last thing Proxmox is asked before the command: whose VM it is.
  let reads = 0; a.answer = seen => { if (seen.what === 'config' && ++reads === 1) { f.store.db.prepare('UPDATE desktops SET pve_vmid=NULL WHERE id=?').run(f.ids(2, 100)); f.store.db.prepare('UPDATE desktops SET pve_conn=2 WHERE id=?').run(one); } return false; };
  f.power.configMs = 1e9; f.forget();
  await assert.rejects(f.submit(one, 'stop'), error => error.code === 'desktop_changed');
  assert.ok(reads >= 1); assert.deepEqual([a, b].flatMap(fake => fake.asked('status/stop')), []); assert.equal(f.task(one).exit_status, 'request_rejected');
});

test('a VM that one Proxmox no longer has is not a Proxmox that does not answer', async t => {
  const f = await world(t, { count: 2, vmids: [100] }), [, b] = f.fakes; b.vms.delete(100);
  await f.power.refresh(); await until(async () => { await f.power.refreshSoon({ maxAgeMs: 0 }); return f.power.connectionError(2) === null; }, 'its own answer counts');
  for (let round = 0; round < 3; round++) { await f.power.refresh({ maxAgeMs: 0 }); assert.equal(f.power.dead(2), false); }
  assert.equal(f.view(f.ids(2, 100)).error, 'proxmox_request_failed');
});

test('a second connection that is added and its first Host are read without anything being started again', async t => {
  const f = await world(t, { count: 1 }); await f.power.refresh();
  const [fake] = await severalProxmox(t, 1, { vmids: [] }); fake.allowStrangers = true; // (its own numbers are those of the first one)
  const { addConnection } = await import('../src/proxmox-connections.mjs');
  const n = f.store.transaction(() => addConnection(f.store, { name: '지점', sealed: f.vault.seal(fake.settings()) })); assert.equal(n, 2);
  await f.power.refresh({ maxAgeMs: 0 }); assert.deepEqual(fake.requests.filter(seen => seen.what !== 'version'), [], 'nothing of it is registered: only whether it answers is asked'); assert.equal(f.power.connectionError(2), null);
  fake.vms.set(100, { ...f.fake(1).vms.get(100), uuid: machineUuid(7, 100) }); f.store.syncProxmox([{ vmid: 100, node: 'pve', name: 'VM', status: 'running', machineUuid: machineUuid(7, 100) }], f.actor, Date.now(), 2);
  enroll(f.store, f.ids(2, 100), machineUuid(7, 100)); await f.power.refresh({ maxAgeMs: 0 }); assert.equal(f.view(f.ids(2, 100)).state, 'running');
});
