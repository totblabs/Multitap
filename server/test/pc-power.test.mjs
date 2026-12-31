import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes, randomUUID } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

// Local PC power (pc-power-v1) through the real broker routes and a fake Host
// channel. No Windows call runs here and nothing is ever restarted: the
// "Host" is this test's WebSocket, and Wake-on-LAN goes to a recording stub.
const origin = 'https://pc-power.invalid';
const pcUuid = 'a1234567-89ab-cdef-8123-0123456789ab';
const pcId = 'pc-' + pcUuid;
const mac = 'D8:BB:C1:12:34:56';
const caps = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };

async function fixture(t, { wakeMs = 240000, replyMs = 15000, endMs, sendWake, wakeBlocked } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  // Added to the clock of the power requests, so that a test can let their time pass.
  const clock = { ahead: 0 };
  const tokens = {};
  for (const [name, role, purpose] of [['alice', 'user', 'client'], ['bob', 'user', 'client'], ['carol', 'user', 'client'], ['admin', 'admin', 'admin']]) {
    store.addUser({ name, passwordHash: 'fixture', role });
    tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, purpose);
  }
  store.syncProxmox([{ vmid: 149, node: 'fixture', name: 'VM', status: 'running' }], 'fixture');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  // An approved physical PC exactly as local-pc.mjs records one.
  const hostToken = newToken(), hostId = randomUUID(), now = Date.now();
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc','fixture','Windows',1,?)").run(pcId, 'TOWER-PC', now);
  store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(hostId, pcId, tokenHash(hostToken), 'TOWER-PC', pcUuid, '0.2.146', now);
  store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(pcId, hostId, pcUuid, now, 'fixture');
  store.replaceVmAssignments('alice', [pcId], 'fixture'); store.replaceVmAssignments('bob', [pcId], 'fixture');
  const woken = [];
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox: { inventory: async () => [{ vmid: 149, node: 'fixture', name: 'VM', status: 'running' }] },
    relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, pcPowerOptions: { tickMs: 10, wakeMs, replyMs, now: () => Date.now() + clock.ahead, ...(endMs === undefined ? {} : { endMs }), sendWake: sendWake ?? (async macs => { woken.push(macs); return macs.length; }), ...(wakeBlocked ? { wakeBlocked } : {}) }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const client = async (as, method, path, body) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens[as], ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    const text = await response.text();
    return { status: response.status, body: JSON.parse(text), text };
  };
  async function host({ hello = { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [{ mac: mac.replaceAll(':', '-').toLowerCase(), wakeEnabled: true, magicPacket: null }] } } = {}) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
    await once(ws, 'open');
    const queue = [], waiting = [];
    ws.on('message', data => { const value = JSON.parse(data.toString()); const index = waiting.findIndex(w => w.predicate(value)); if (index < 0) queue.push(value); else { const w = waiting.splice(index, 1)[0]; clearTimeout(w.timer); w.resolve(value); } });
    ws.json = value => ws.send(JSON.stringify(value));
    ws.take = (predicate, ms = 2000) => { const index = queue.findIndex(predicate); if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]); return new Promise((resolve, reject) => { waiting.push({ predicate, resolve, timer: setTimeout(() => reject(new Error('message_timeout')), ms) }); }); };
    ws.none = async (predicate, ms = 150) => { await new Promise(resolve => setTimeout(resolve, ms)); assert.equal(queue.some(predicate), false); };
    // A heartbeat of a Windows that has run for `uptimeSeconds` (host-resources-v2), or of a Host that does not tell.
    ws.beat = async uptimeSeconds => { ws.json({ type: 'host.heartbeat', version: '0.2.146', resources: { cpuPercent: 5, cpuCount: 8, memoryUsedBytes: 4e9, memoryTotalBytes: 16e9, ...(uptimeSeconds === undefined ? {} : { uptimeSeconds }) } }); await ws.take(v => v.type === 'host.heartbeat.ack'); };
    if (hello) ws.json(hello);
    ws.json({ type: 'host.capabilities', capabilities: caps }); await ws.take(v => v.type === 'host.capabilities.ack');
    t.after(() => ws.terminate());
    return ws;
  }
  const pc = async (as = 'alice') => (await client(as, 'GET', '/desktops')).body.desktops.find(d => d.id === pcId);
  const until = async (read, predicate, label) => { for (let i = 0; i < 300; i++) { const value = await read(); if (predicate(value)) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out waiting for ' + label); };
  const gone = () => until(pc, d => d?.host?.connected === false, 'Host offline');
  const close = async ws => { ws.close(); await gone(); };
  // Windows ends: it stops the Host's service, which says so before it closes.
  const goodbye = async ws => { ws.json({ type: 'host.closing', reason: 'service_stopping' }); await gone(); };
  const task = (id, as = 'alice') => async () => (await client(as, 'GET', `/desktops/${pcId}/power/tasks/${id}`)).body.powerTask;
  // 종료 or 다시 시작 through this account, as far as the Host; the answer is the test's.
  const ask = async (ws, action, as = 'alice') => {
    const submitted = await client(as, 'POST', `/desktops/${pcId}/power`, { action });
    assert.equal(submitted.status, 202, submitted.text);
    const id = submitted.body.powerTask.id;
    assert.deepEqual(await ws.take(v => v.type === 'host.power.request'), { type: 'host.power.request', requestId: id, action });
    return id;
  };
  const taken = async (ws, action, as = 'alice') => {
    const id = await ask(ws, action, as);
    ws.json({ type: 'host.power.result', requestId: id, state: 'accepted', code: '' });
    await until(task(id, as), v => v.status !== 'submitted', 'the answer');
    return id;
  };
  const audit = () => store.auditLog().map(row => `${row.event}:${row.subject}`);
  // The PC's row of the Host list, which an open administrator page reads again and again.
  const hostRow = async () => (await (await fetch(base + '/api/v1/admin/hosts', { headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin } })).json()).hosts.find(row => row.desktopId === pcId);
  return { store, client, host, pc, until, close, woken, clock, goodbye, task, ask, taken, audit, hostRow, relay: server.relay };
}

test('A Host before pc-power-v1 is offered no PC power and receives no request', async t => {
  const f = await fixture(t), legacy = await f.host({ hello: null });
  const desktop = await f.pc();
  assert.deepEqual(desktop.pcPower, { protocol: 'pc-power-v1', actions: [], wake: false, busy: false });
  assert.equal(Object.hasOwn(desktop, 'powerState'), false);
  const refused = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'reboot' });
  assert.equal(refused.status, 409); assert.equal(refused.body.error.code, 'pc_power_unsupported');
  await legacy.none(v => v.type === 'host.power.request');
  assert.ok(f.store.auditLog().some(row => row.event === 'power_refused' && row.subject === `${pcId}:reboot:pc_power_unsupported`));
});

test('다시 시작 goes to the assigned PC Host once, the end of its Windows ends the task, and no client sees the MAC', async t => {
  const f = await fixture(t), host = await f.host();
  const listed = await f.until(f.pc, d => d.pcPower.actions.length === 2, 'announced actions');
  assert.deepEqual(listed.pcPower, { protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: true, wakeSender: 'server', busy: false });
  const listing = await f.client('alice', 'GET', '/desktops');
  assert.doesNotMatch(listing.text, /D8[:-]BB|d8[:-]bb/i);
  // Not assigned: the ordinary 404, nothing reaches the Host.
  assert.equal((await f.client('carol', 'POST', `/desktops/${pcId}/power`, { action: 'reboot' })).status, 404);
  assert.equal((await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'stop' })).body.error.code, 'invalid_power_action');
  const submitted = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'reboot' });
  assert.equal(submitted.status, 202);
  assert.equal(submitted.body.powerTask.status, 'submitted'); assert.equal(submitted.body.powerBusy, true); assert.equal(submitted.body.canForceStop, false);
  assert.doesNotMatch(submitted.text, /D8[:-]BB/i);
  const request = await host.take(v => v.type === 'host.power.request');
  assert.deepEqual(Object.keys(request).sort(), ['action', 'requestId', 'type']);
  assert.deepEqual({ action: request.action, requestId: request.requestId }, { action: 'reboot', requestId: submitted.body.powerTask.id });
  // A second action while one is open is refused before the Host.
  const again = await f.client('bob', 'POST', `/desktops/${pcId}/power`, { action: 'shutdown' });
  assert.equal(again.status, 409); assert.equal(again.body.error.code, 'power_in_progress');
  await host.none(v => v.type === 'host.power.request');
  // Another account cannot read this account's task.
  assert.equal((await f.client('bob', 'GET', `/desktops/${pcId}/power/tasks/${request.requestId}`)).status, 404);
  host.json({ type: 'host.power.result', requestId: request.requestId, state: 'accepted', code: '' });
  // Windows took it. That it also ends is said by its Host, whose service it stops.
  const under = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${request.requestId}`)).body, v => v.powerTask.status !== 'submitted', 'accepted');
  assert.deepEqual([under.powerTask.status, under.powerTask.exitStatus, under.powerBusy], ['running', null, true]);
  await f.goodbye(host);
  const done = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${request.requestId}`)).body, v => v.powerTask.status === 'stopped', 'the end');
  assert.equal(done.powerTask.exitStatus, 'OK'); assert.equal(done.powerTask.action, 'reboot'); assert.equal(done.powerBusy, false);
  const audit = f.store.auditLog().map(row => `${row.event}:${row.subject}`);
  assert.ok(audit.includes(`power_submitted:${pcId}:reboot`)); assert.ok(audit.includes(`pc_power_accepted:${pcId}:reboot`));
});

test('A Host refusal reaches the client as its fixed code; a silent Host ends as unknown', async t => {
  const f = await fixture(t, { replyMs: 100 }), host = await f.host();
  await f.until(f.pc, d => d.pcPower.actions.length === 2, 'announced actions');
  const first = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'shutdown' });
  const request = await host.take(v => v.type === 'host.power.request');
  // Codes outside the fixed list are ignored (the reply timeout then decides).
  host.json({ type: 'host.power.result', requestId: request.requestId, state: 'refused', code: 'Access is denied.' });
  host.json({ type: 'host.power.result', requestId: request.requestId, state: 'refused', code: 'machine_locked' });
  const refused = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${first.body.powerTask.id}`)).body, v => v.powerTask.status !== 'submitted', 'refusal');
  assert.deepEqual([refused.powerTask.status, refused.powerTask.exitStatus], ['stopped', 'machine_locked']);
  assert.ok(f.store.auditLog().some(row => row.event === 'pc_power_refused' && row.subject === `${pcId}:shutdown:machine_locked`));
  const second = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'reboot' });
  await host.take(v => v.type === 'host.power.request');
  const silent = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${second.body.powerTask.id}`)).body, v => v.powerTask.status !== 'submitted', 'reply timeout');
  assert.deepEqual([silent.powerTask.status, silent.powerTask.exitStatus], ['unknown', 'host_no_response']);
});

// pc-power-force-v1: Windows takes no ordinary request while the PC is locked, and nobody can unlock it from afar.
const forcing = { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], force: 'pc-power-force-v1' };
const refusedAsLocked = async (f, host, action, as = 'alice', code = 'machine_locked') => {
  const id = await f.ask(host, action, as);
  host.json({ type: 'host.power.result', requestId: id, state: 'refused', code });
  return f.until(f.task(id, as), v => v.status !== 'submitted', 'the refusal');
};
const force = (f, action, as = 'alice', word = true) => f.client(as, 'POST', `/desktops/${pcId}/power`, { action, force: word });

test('A locked PC is restarted or turned off by force, once, for the account Windows refused', async t => {
  for (const action of ['reboot', 'shutdown']) {
    const f = await fixture(t), host = await f.host({ hello: forcing });
    const refused = await refusedAsLocked(f, host, action);
    assert.deepEqual([refused.status, refused.exitStatus, refused.canForce], ['stopped', 'machine_locked', true]);
    // Only that account, and only what was refused.
    assert.equal((await force(f, action, 'bob')).body.error.code, 'force_not_offered');
    assert.equal((await force(f, action === 'reboot' ? 'shutdown' : 'reboot')).body.error.code, 'force_not_offered');
    assert.equal((await force(f, action, 'carol')).status, 404);
    await host.none(v => v.type === 'host.power.request');
    const sent = await force(f, action);
    assert.equal(sent.status, 202, sent.text);
    const id = sent.body.powerTask.id;
    assert.deepEqual(await host.take(v => v.type === 'host.power.request'), { type: 'host.power.request', requestId: id, action, force: true });
    host.json({ type: 'host.power.result', requestId: id, state: 'accepted', code: '' });
    await f.until(f.task(id), v => v.status === 'running', 'the acceptance');
    await f.goodbye(host);
    const ended = await f.task(id)();
    assert.deepEqual([ended.status, ended.exitStatus, Object.hasOwn(ended, 'canForce')], ['stopped', 'OK', false]);
    const audit = f.audit();
    assert.ok(audit.includes(`power_submitted:${pcId}:${action}:force`) && audit.includes(`pc_power_accepted:${pcId}:${action}:force`), JSON.stringify(audit));
    assert.ok(audit.includes(`power_refused:${pcId}:${action}:force_not_offered`));
  }
});

test('Force is offered for nothing but a locked PC whose Host can do it, and not for ever', async t => {
  // A Host from before it: the refusal as ever.
  const old = await fixture(t), before = await old.host(), plain = await refusedAsLocked(old, before, 'reboot');
  assert.deepEqual([plain.exitStatus, Object.hasOwn(plain, 'canForce')], ['machine_locked', false]);
  assert.equal((await force(old, 'reboot')).body.error.code, 'force_not_offered');
  // Every other refusal, and no refusal at all.
  for (const code of ['other_users_signed_in', 'shutdown_in_progress', 'privilege_unavailable', 'shutdown_failed', 'invalid_request']) {
    const g = await fixture(t), line = await g.host({ hello: forcing });
    assert.equal((await force(g, 'reboot')).body.error.code, 'force_not_offered');
    const other = await refusedAsLocked(g, line, 'reboot', 'alice', code);
    assert.deepEqual([other.exitStatus, Object.hasOwn(other, 'canForce')], [code, false]);
    assert.equal((await force(g, 'reboot')).body.error.code, 'force_not_offered', code);
  }
  // Only true is the word.
  const f = await fixture(t), host = await f.host({ hello: forcing });
  await refusedAsLocked(f, host, 'reboot');
  for (const word of ['true', 1, null, {}]) assert.equal((await force(f, 'reboot', 'alice', word)).status, 400, JSON.stringify(word));
  assert.equal((await force(f, 'start')).status, 400);
  await host.none(v => v.type === 'host.power.request');
  // Asked again without the word is an ordinary request, and its refusal offers force anew.
  const again = await refusedAsLocked(f, host, 'reboot');
  assert.equal(again.canForce, true);
  f.clock.ahead = 301000;
  assert.equal((await force(f, 'reboot')).body.error.code, 'force_not_offered');
  assert.equal(Object.hasOwn(await f.task(again.id)(), 'canForce'), false);
  // Refused once more although forced: that one offers nothing by itself.
  const h = await fixture(t), channel = await h.host({ hello: forcing }), fresh = await refusedAsLocked(h, channel, 'shutdown');
  const sent = await force(h, 'shutdown'); await channel.take(v => v.type === 'host.power.request');
  channel.json({ type: 'host.power.result', requestId: sent.body.powerTask.id, state: 'refused', code: 'other_users_signed_in' });
  const told = await h.until(h.task(sent.body.powerTask.id), v => v.status !== 'submitted', 'the refusal');
  assert.deepEqual([fresh.canForce, told.exitStatus, Object.hasOwn(told, 'canForce')], [true, 'other_users_signed_in', false]);
  assert.equal((await force(h, 'shutdown')).body.error.code, 'force_not_offered');
});

test('A PC that went away meanwhile is not asked by force, and a VM knows no such word', async t => {
  const f = await fixture(t), host = await f.host({ hello: forcing });
  await refusedAsLocked(f, host, 'reboot');
  await f.close(host);
  assert.equal((await force(f, 'reboot')).body.error.code, 'invalid_power_state');
  f.store.replaceVmAssignments('alice', [pcId, 'pve-149'], 'fixture');
  const vm = await f.client('alice', 'POST', '/desktops/pve-149/power', { action: 'reboot', force: true });
  assert.deepEqual([vm.status, vm.body.error.code], [400, 'invalid_request']);
});

test('켜기 sends Wake-on-LAN to the stored MAC of an offline PC and ends when its Host connects', async t => {
  const f = await fixture(t), host = await f.host();
  await f.until(f.pc, d => d.pcPower.wake === true, 'wake report');
  // Online: no 켜기.
  assert.equal((await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' })).body.error.code, 'invalid_power_state');
  await f.close(host);
  const offline = await f.pc();
  assert.deepEqual(offline.pcPower.actions, ['start']);
  assert.equal((await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'reboot' })).body.error.code, 'invalid_power_state');
  const started = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  assert.equal(started.status, 202); assert.equal(started.body.powerTask.status, 'running');
  assert.deepEqual(f.woken, [[mac]]);
  assert.ok(f.store.auditLog().some(row => row.event === 'pc_wake_sent' && row.subject === pcId));
  await f.host();
  const online = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${started.body.powerTask.id}`)).body, v => v.powerTask.status === 'stopped', 'online');
  assert.equal(online.powerTask.exitStatus, 'OK'); assert.equal(online.power.state, 'running');
  assert.ok(f.store.auditLog().some(row => row.event === 'pc_wake_online' && row.subject === pcId));
});

test('A PC that does not come back ends as wake_timeout; a PC without a wired adapter cannot be woken', async t => {
  const f = await fixture(t, { wakeMs: 100 });
  await f.close(await f.host());
  const started = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  const expired = await f.until(async () => (await f.client('alice', 'GET', `/desktops/${pcId}/power/tasks/${started.body.powerTask.id}`)).body, v => v.powerTask.status === 'stopped', 'timeout');
  assert.equal(expired.powerTask.exitStatus, 'wake_timeout');
  assert.ok(f.store.auditLog().some(row => row.event === 'pc_wake_timeout'));
  // The administrator sees the stored report; the latest report replaces it.
  const inventory = f.store.inventory().desktops.find(d => d.id === pcId);
  assert.deepEqual(inventory.wake.adapters, [{ mac, wakeEnabled: true, magicPacket: null }]);
  await f.close(await f.host({ hello: { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [] } }));
  assert.deepEqual((await f.pc()).pcPower, { protocol: 'pc-power-v1', actions: [], wake: false, busy: false, task: { ...expired.powerTask } });
  const none = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  assert.equal(none.status, 409); assert.equal(none.body.error.code, 'pc_wake_unavailable');
  assert.equal(f.woken.length, 1);
});

test('켜기 that could not send a packet ends as wake_send_failed and records why (a PC wake failure, not a VM power failure)', async t => {
  const f = await fixture(t, { sendWake: async () => { throw Object.assign(new Error('wake_send_failed'), { reason: 'EPERM' }); } });
  await f.close(await f.host());
  const started = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  assert.equal(started.body.powerTask.status, 'stopped');
  assert.equal(started.body.powerTask.exitStatus, 'wake_send_failed');
  const rows = f.store.auditLog().map(row => [row.event, row.subject]);
  assert.ok(rows.some(([event, subject]) => event === 'pc_wake_failed' && subject === `${pcId}:EPERM`), JSON.stringify(rows));
  assert.ok(!rows.some(([event]) => event === 'power_failed' || event === 'pc_wake_sent'));
});

test('켜기 on a broker that cannot reach the PC network (a Docker bridge) ends at once as NO_LAN_SENDER and sends nothing', async t => {
  const f = await fixture(t, { wakeBlocked: () => 'NO_LAN_SENDER' });
  await f.close(await f.host());
  const started = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  assert.equal(started.body.powerTask.status, 'stopped');
  assert.equal(started.body.powerTask.exitStatus, 'wake_send_failed');
  assert.equal(f.woken.length, 0, 'no packet was handed to the bridge');
  const rows = f.store.auditLog().map(row => [row.event, row.subject]);
  assert.ok(rows.some(([event, subject]) => event === 'pc_wake_failed' && subject === `${pcId}:NO_LAN_SENDER`), JSON.stringify(rows));
  assert.ok(!rows.some(([event]) => event === 'pc_wake_sent' || event === 'power_failed'));
});

test('A Host that could not read its adapters keeps the last wake report', async t => {
  const f = await fixture(t);
  await f.close(await f.host());
  await f.close(await f.host({ hello: { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'] } }));
  assert.deepEqual(f.store.inventory().desktops.find(d => d.id === pcId).wake.adapters, [{ mac, wakeEnabled: true, magicPacket: null }]);
  assert.deepEqual((await f.pc()).pcPower.actions, ['start']);
});

test('Malformed wake reports store nothing', async t => {
  const f = await fixture(t);
  for (const wake of [[{ mac: '01:00:5E:00:00:01' }], [{ mac: '00:00:00:00:00:00' }], [{ mac: mac, wakeEnabled: 'yes' }], [{ mac, extra: 1 }], Array(9).fill({ mac })]) {
    await f.close(await f.host({ hello: { type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['reboot'], wake } }));
    assert.equal(f.store.db.prepare('SELECT count(*) n FROM pc_wake').get().n, 0, JSON.stringify(wake));
  }
});

// A 종료 or 다시 시작 Windows took and did not carry out (2026-12-27: a Windows that stood still accepted both, and nothing
// said that neither happened). Every day it is a program with an unsaved document, which holds it for as long as
// nobody answers in front of the PC.
test('A request Windows took is under way until the PC has ended: an update waits for it, a picture does not end for it', async t => {
  const f = await fixture(t), host = await f.host(), { pcPower, hostUpdate } = f.relay;
  const id = await f.ask(host, 'shutdown');
  assert.equal(f.relay.powerBusy(pcId), true);
  host.json({ type: 'host.power.result', requestId: id, state: 'accepted', code: '' });
  await f.until(f.task(id), v => v.status === 'running', 'the acceptance');
  assert.deepEqual([pcPower.busy(pcId), pcPower.working(), hostUpdate.busy(pcId), pcPower.explainsAbsence(pcId, Date.now() - 60000)], [true, true, true, true]);
  // The PC may stay on: a stream whose line drops now is kept for the Host's return, and the displays can be changed.
  assert.equal(f.relay.powerBusy(pcId), false);
  const mine = (await f.pc()).pcPower, theirs = (await f.pc('bob')).pcPower;
  assert.deepEqual([mine.busy, mine.task.id, mine.task.status, mine.task.exitStatus], [true, id, 'running', null]);
  assert.deepEqual([theirs.busy, Object.hasOwn(theirs, 'task')], [true, false]);
  await f.goodbye(host);
  const ended = await f.task(id)();
  assert.deepEqual([ended.status, ended.exitStatus], ['stopped', 'OK']);
  assert.deepEqual([pcPower.busy(pcId), pcPower.working(), hostUpdate.busy(pcId), pcPower.explainsAbsence(pcId, Date.now() - 60000)], [false, false, false, true]);
  assert.deepEqual(f.audit().filter(row => row.startsWith('pc_power_')), [`pc_power_accepted:${pcId}:shutdown`]);
});

test('A PC that is still on 75 seconds after Windows took the request ends as windows_still_on, with a row of its own in the log', async t => {
  for (const action of ['reboot', 'shutdown']) {
    const f = await fixture(t), host = await f.host(), id = await f.taken(host, action);
    f.clock.ahead = 70000;
    // Asked again and again, as the app does.
    for (let i = 0; i < 5; i++) assert.equal((await f.task(id)()).status, 'running');
    f.clock.ahead = 76000;
    const ended = await f.until(f.task(id), v => v.status !== 'running', 'the end');
    assert.deepEqual([ended.status, ended.exitStatus, ended.action], ['stopped', 'windows_still_on', action]);
    const listed = (await f.pc()).pcPower;
    assert.deepEqual([listed.busy, listed.task], [false, ended]);
    assert.deepEqual([f.relay.pcPower.working(), f.relay.hostUpdate.busy(pcId)], [false, false]);
    // Nobody asked for more: nothing is sent again, and it is told once.
    await host.none(v => v.type === 'host.power.request');
    assert.deepEqual(f.audit().filter(row => row.startsWith('pc_power_')).sort(), [`pc_power_accepted:${pcId}:${action}`, `pc_power_timeout:${pcId}:${action}`]);
    // The person may ask again, and a PC that goes away now is one that was told to.
    assert.equal(f.relay.pcPower.explainsAbsence(pcId, Date.now() - 60000), true);
    await f.ask(host, 'shutdown');
  }
});

test('종료 goes to a PC that does not carry out its 다시 시작, and gets a time of its own', async t => {
  const f = await fixture(t), host = await f.host(), first = await f.taken(host, 'reboot');
  f.clock.ahead = 37000;
  // Another account that may use the PC, as well as this one.
  const second = await f.ask(host, 'shutdown', 'bob');
  assert.equal((await f.task(first)()).status, 'running');
  const third = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'shutdown' });
  assert.deepEqual([third.status, third.body.error.code], [409, 'power_in_progress']);
  host.json({ type: 'host.power.result', requestId: second, state: 'accepted', code: '' });
  await f.until(f.task(second, 'bob'), v => v.status === 'running', 'the second acceptance');
  // Whoever pressed the first one is told nothing more of it.
  const replaced = await f.task(first)();
  assert.deepEqual([replaced.status, replaced.exitStatus], ['superseded', null]);
  assert.equal((await f.client('bob', 'GET', `/desktops/${pcId}/power/tasks/${first}`)).status, 404);
  f.clock.ahead = 100000;
  for (let i = 0; i < 5; i++) assert.equal((await f.task(second, 'bob')()).status, 'running');
  f.clock.ahead = 113000;
  assert.equal((await f.until(f.task(second, 'bob'), v => v.status !== 'running', 'the end')).exitStatus, 'windows_still_on');
  assert.deepEqual(f.audit().filter(row => row.startsWith('pc_power_timeout')), [`pc_power_timeout:${pcId}:shutdown`]);
});

test('A second request that Windows does not take leaves the first one under way', async t => {
  for (const end of ['refused', 'unanswered', 'goodbye']) {
    const f = await fixture(t, { replyMs: 300 }), host = await f.host(), first = await f.taken(host, 'reboot');
    const second = await f.ask(host, 'shutdown');
    if (end === 'refused') host.json({ type: 'host.power.result', requestId: second, state: 'refused', code: 'shutdown_in_progress' });
    if (end === 'goodbye') await f.goodbye(host);
    const told = await f.until(f.task(second), v => v.status !== 'submitted', 'the end of the second');
    assert.deepEqual([told.status, told.exitStatus], { refused: ['stopped', 'shutdown_in_progress'], unanswered: ['unknown', 'host_no_response'], goodbye: ['unknown', 'host_disconnected'] }[end], end);
    if (end === 'goodbye') { assert.deepEqual([(await f.task(first)()).exitStatus, (await f.pc()).pcPower.task.id], ['OK', first]); continue; }
    const listed = (await f.pc()).pcPower;
    assert.deepEqual([listed.busy, listed.task.id, listed.task.status, f.relay.powerBusy(pcId)], [true, first, 'running', false], end);
    f.clock.ahead = 76000;
    assert.equal((await f.until(f.task(first), v => v.status !== 'running', 'the end of the first')).exitStatus, 'windows_still_on', end);
    assert.equal((await f.task(second)()).id, second, end);
  }
});

test('A line that drops is no PC that has ended: the Host that comes back says since when its Windows runs', async t => {
  // The same Windows on a new channel: it still has not done what it was asked for.
  const same = await fixture(t), line = await same.host(), held = await same.taken(line, 'reboot');
  await same.close(line);
  assert.deepEqual([(await same.task(held)()).status, (await same.pc()).pcPower.busy], ['running', true]);
  const again = await same.host(); await again.beat(3600);
  same.clock.ahead = 70000;
  for (let i = 0; i < 5; i++) assert.equal((await same.task(held)()).status, 'running');
  same.clock.ahead = 76000;
  assert.equal((await same.until(same.task(held), v => v.status !== 'running', 'the end')).exitStatus, 'windows_still_on');
  // Another Windows: the PC restarted, though no goodbye was heard.
  const fresh = await fixture(t), before = await fresh.host(), restarted = await fresh.taken(before, 'reboot');
  await fresh.close(before);
  const back = await fresh.host();
  for (let i = 0; i < 5; i++) assert.equal((await fresh.task(restarted)()).status, 'running', 'it has not told yet');
  await back.beat(0);
  assert.equal((await fresh.until(fresh.task(restarted), v => v.status !== 'running', 'the restart')).exitStatus, 'OK');
  assert.ok(!fresh.audit().some(row => row.startsWith('pc_power_timeout')));
});

test('A PC that went away without a goodbye is off once the time is over, and a Host that is just back is heard first', async t => {
  const off = await fixture(t), line = await off.host(), shut = await off.taken(line, 'shutdown');
  await off.close(line);
  off.clock.ahead = 70000;
  for (let i = 0; i < 5; i++) assert.equal((await off.task(shut)()).status, 'running');
  off.clock.ahead = 76000;
  assert.equal((await off.until(off.task(shut), v => v.status !== 'running', 'the end')).exitStatus, 'OK');
  for (const [told, uptime, exit] of [['the same Windows', 3600, 'windows_still_on'], ['a Host that does not tell', undefined, 'OK'], ['nothing', null, 'OK']]) {
    const f = await fixture(t), host = await f.host(), id = await f.taken(host, 'reboot');
    await f.close(host);
    const back = await f.host();
    f.clock.ahead = 76000;
    for (let i = 0; i < 5; i++) assert.equal((await f.task(id)()).status, 'running', told);
    if (uptime === null) f.clock.ahead = 101000; else await back.beat(uptime);
    assert.equal((await f.until(f.task(id), v => v.status !== 'running', told)).exitStatus, exit, told);
  }
});

test('A PC that ends after all takes the failure back; a line that drops and an update of its Host do not', async t => {
  for (const [how, exit] of [['goodbye', 'OK'], ['drop', 'windows_still_on'], ['update', 'windows_still_on']]) {
    const f = await fixture(t), host = await f.host(), id = await f.taken(host, 'reboot');
    f.clock.ahead = 76000;
    await f.until(f.task(id), v => v.status !== 'running', 'the end');
    if (how === 'update') f.relay.hostUpdate.ending = () => true;
    await (how === 'drop' ? f.close(host) : f.goodbye(host));
    assert.equal((await f.task(id)()).exitStatus, exit, how);
    assert.ok(f.audit().includes(`pc_power_timeout:${pcId}:reboot`), how);
  }
});

test('켜기 is there for a PC that went away without a goodbye', async t => {
  const f = await fixture(t), host = await f.host(), shut = await f.taken(host, 'shutdown');
  await f.close(host);
  assert.deepEqual((await f.pc()).pcPower.actions, ['start']);
  const started = await f.client('alice', 'POST', `/desktops/${pcId}/power`, { action: 'start' });
  assert.equal(started.status, 202); assert.deepEqual(f.woken, [[mac]]);
  assert.equal((await f.task(shut)()).status, 'superseded');
  await f.host();
  assert.equal((await f.until(f.task(started.body.powerTask.id), v => v.status === 'stopped', 'online')).exitStatus, 'OK');
});

test('The administrator sees which request a PC did not carry out, until it is used, started, gone or asked again', async t => {
  for (const then of ['used', 'started', 'gone', 'asked again']) {
    const f = await fixture(t, { endMs: 100 }), host = await f.host(), id = await f.taken(host, 'reboot');
    await f.until(f.task(id), v => v.status !== 'running', 'the end');
    assert.equal((await f.hostRow()).stillOn, 'reboot', then);
    // The same Windows tells how long it runs: nothing has changed.
    await host.beat(3600);
    assert.equal((await f.hostRow()).stillOn, 'reboot', then);
    if (then === 'used') f.store.markUsed(f.store.findUser('bob').id, pcId);
    if (then === 'started') { await f.close(host); await (await f.host()).beat(0); }
    if (then === 'gone') await f.close(host);
    if (then === 'asked again') await f.ask(host, 'shutdown');
    const row = await f.hostRow();
    assert.deepEqual([Object.hasOwn(row, 'stillOn'), row.connected], [false, then !== 'gone'], then);
  }
});
