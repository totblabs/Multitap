import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes, randomUUID } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { hostAwake } from '../src/pc-power.mjs';

// host-awake-v1 through the real broker routes and fake Host channels: 절전하지 않기 of an approved PC. The
// "Hosts" are this test's WebSockets; no Windows is asked anything here.
const origin = 'https://pc-awake.invalid';
const caps = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };
const pcs = Object.fromEntries(['tower', 'other'].map((name, index) => [name, { uuid: `b1234567-89ab-cdef-8123-0123456789a${index}`, id: `pc-b1234567-89ab-cdef-8123-0123456789a${index}`, name: name.toUpperCase() }]));
const tower = pcs.tower.id;
const hello = awake => ({ type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [], ...(awake === undefined ? {} : { awake }) });
const told = enabled => ({ protocol: 'host-awake-v1', enabled });

async function fixture(t, { awakeMs = 5000 } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const tokens = {};
  for (const [name, role, purpose] of [['admin', 'admin', 'admin'], ['alice', 'user', 'client'], ['bob', 'user', 'client']]) { store.addUser({ name, passwordHash: 'fixture', role }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, purpose); }
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  // The first setup is done: the console's own routes answer.
  store.keepSetting('proxmox_initialized', '1');
  const now = Date.now();
  for (const pc of Object.values(pcs)) {
    pc.token = newToken(); pc.hostId = randomUUID();
    store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc','fixture','Windows',1,?)").run(pc.id, pc.name, now);
    store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(pc.hostId, pc.id, tokenHash(pc.token), pc.name, pc.uuid, '1.1.101', now);
    store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(pc.id, pc.hostId, pc.uuid, now, 'fixture');
  }
  store.replaceVmAssignments('alice', [tower], 'fixture');
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox: { inventory: async () => [] },
    relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, pcPowerOptions: { tickMs: 10, awakeMs, sendWake: async () => 0 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const client = async (method, path, body, who = 'alice') => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens[who], ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    const text = await response.text();
    return { status: response.status, body: JSON.parse(text), text };
  };
  async function host(name, message) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + pcs[name].token, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
    await once(ws, 'open');
    const queue = [], waiting = [];
    ws.on('message', data => { const value = JSON.parse(data.toString()); const index = waiting.findIndex(w => w.predicate(value)); if (index < 0) queue.push(value); else { const w = waiting.splice(index, 1)[0]; clearTimeout(w.timer); w.resolve(value); } });
    ws.json = value => ws.send(JSON.stringify(value));
    ws.take = (predicate, ms = 2000) => { const index = queue.findIndex(predicate); if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]); return new Promise((resolve, reject) => { waiting.push({ predicate, resolve, timer: setTimeout(() => reject(new Error('No such Host message')), ms) }); }); };
    ws.none = async (predicate, ms = 150) => { await new Promise(resolve => setTimeout(resolve, ms)); assert.equal(queue.some(predicate), false); };
    if (message) ws.json(message);
    ws.json({ type: 'host.capabilities', capabilities: caps }); await ws.take(v => v.type === 'host.capabilities.ack');
    t.after(() => ws.terminate());
    return ws;
  }
  const listed = async (who = 'alice') => (await client('GET', '/desktops', undefined, who)).body.desktops.find(d => d.id === tower);
  const until = async (read, predicate, label) => { for (let i = 0; i < 300; i++) { const value = await read(); if (predicate(value)) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out waiting for ' + label); };
  const power = async () => (await listed()).pcPower;
  const set = (enabled, who = 'alice', id = tower) => client('PUT', `/desktops/${id}/power/awake`, { enabled }, who);
  const asked = ws => ws.take(v => v.type === 'host.awake.set');
  const inventory = async () => (await (await fetch(base + '/api/v1/admin/inventory', { headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin } })).json());
  const audit = () => store.auditLog().map(row => `${row.event}:${row.subject}`).filter(row => row.startsWith('pc_awake')).reverse();
  // The console's route: the administrator's cookie and the CSRF token of that sign-in.
  const admin = async (method, path, body, { csrf = vault.csrf(tokens.admin), cookie = tokens.admin } = {}) => {
    const response = await fetch(base + '/api/v1/admin' + path, { method, headers: { Origin: origin, Cookie: '__Secure-multitap-admin=' + cookie, ...(csrf ? { 'X-CSRF-Token': csrf } : {}), ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    return { status: response.status, body: await response.json() };
  };
  return { store, client, host, listed, until, power, set, asked, audit, inventory, admin, tokens };
}

test('the awake field of a hello is exactly a protocol and a true or a false', () => {
  assert.equal(hostAwake(told(true)), true);
  assert.equal(hostAwake(told(false)), false);
  for (const wrong of [null, 0, true, 'on', [], {}, { protocol: 'host-awake-v1' }, { enabled: true }, { protocol: 'host-awake-v2', enabled: true }, { protocol: 'host-awake-v1', enabled: 1 }, { protocol: 'host-awake-v1', enabled: 'true' }, { protocol: 'host-awake-v1', enabled: null }, { ...told(true), extra: 1 }]) assert.equal(hostAwake(wrong), null, JSON.stringify(wrong));
});

test('A PC whose Host can keep it awake is turned on and off from a client: the Host is asked, its answer is what the list says, and both are recorded', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello(told(false)));
  assert.deepEqual(await f.until(f.power, p => p?.actions?.length === 2, 'the hello'), { protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: false, awake: false, busy: false });
  const on = f.set(true);
  const request = await f.asked(ws);
  assert.deepEqual(Object.keys(request).sort(), ['enabled', 'requestId', 'type']);
  assert.match(request.requestId, /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/);
  assert.equal(request.enabled, true);
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: true, code: '' });
  const answer = await on;
  assert.equal(answer.status, 200);
  assert.equal(answer.body.pcPower.awake, true);
  assert.equal(answer.body.power.state, 'running');
  assert.equal((await f.power()).awake, true);
  const off = f.set(false);
  const second = await f.asked(ws);
  assert.equal(second.enabled, false); assert.notEqual(second.requestId, request.requestId);
  ws.json({ type: 'host.awake.result', requestId: second.requestId, enabled: false, code: '' });
  assert.equal((await off).body.pcPower.awake, false);
  assert.equal((await f.power()).awake, false);
  assert.deepEqual(f.audit().sort(), [`pc_awake_off:${tower}`, `pc_awake_on:${tower}`]);
});

test('A Host that starts with a saved choice says so in its hello, and the list shows it without anybody asking', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello(told(true)));
  assert.equal((await f.until(f.power, p => p?.actions?.length === 2, 'the hello')).awake, true);
  await ws.none(v => v.type === 'host.awake.set');
  ws.close();
  const offline = await f.until(f.power, p => p?.actions?.length === 0, 'the tower offline');
  assert.equal('awake' in offline, false, 'a PC that is off shows no switch');
  const refused = await f.set(false);
  assert.deepEqual([refused.status, refused.body.error.code], [409, 'pc_awake_unavailable']);
  assert.deepEqual(f.audit(), []);
});

test('A choice the Host could not make is a refusal with its reason recorded, and the list keeps what the Host holds', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello(told(false)));
  await f.until(f.power, p => p?.awake === false, 'the hello');
  for (const code of ['request_failed', 'save_failed', 'something_else']) {
    const on = f.set(true);
    const request = await f.asked(ws);
    ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false, code });
    const answer = await on;
    assert.deepEqual([answer.status, answer.body.error.code], [409, 'pc_awake_refused']);
    assert.equal((await f.power()).awake, false);
  }
  // A Host that says nothing went wrong and yet holds the other state did not do what was asked.
  const on = f.set(true);
  const request = await f.asked(ws);
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false, code: '' });
  assert.equal((await on).status, 409);
  assert.deepEqual(f.audit(), [`pc_awake_failed:${tower}:on:request_failed`, `pc_awake_failed:${tower}:on:save_failed`, `pc_awake_failed:${tower}:on:unknown`, `pc_awake_failed:${tower}:on:unknown`]);
});

test('A Host that does not answer, answers something else, or goes away ends the request as not answered; one request at a time', async t => {
  const f = await fixture(t, { awakeMs: 250 });
  const ws = await f.host('tower', hello(told(true)));
  const other = await f.host('other', hello(told(false)));
  await f.until(f.power, p => p?.awake === true, 'the hello');
  const off = f.set(false);
  const request = await f.asked(ws);
  const busy = await f.set(true);
  assert.deepEqual([busy.status, busy.body.error.code], [409, 'power_in_progress']);
  // Not this request's answer: another id (what it says the PC holds is what the list already says), another
  // Host, not a true or a false, no code.
  ws.json({ type: 'host.awake.result', requestId: randomUUID(), enabled: true, code: '' });
  other.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false, code: '' });
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: 'false', code: '' });
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false });
  const silent = await off;
  assert.deepEqual([silent.status, silent.body.error.code], [504, 'pc_awake_no_answer']);
  assert.equal((await f.power()).awake, true, 'what the Host last told stays');
  // What another Host says it holds is that Host's own state, with this request's id too.
  other.json({ type: 'host.awake.result', requestId: request.requestId, enabled: true, code: '' });
  await f.until(async () => (await f.inventory()).desktops.find(d => d.id === pcs.other.id)?.awake, value => value === true, 'the other Host telling its own state');
  assert.equal((await f.power()).awake, true);
  assert.deepEqual(f.audit(), [`pc_awake_failed:${tower}:off:no_answer`], 'nobody asked the other PC: no record of a change');
  // The answer after all: the PC did turn it off. The list says what the PC holds, and the change is recorded
  // for the one who asked, once.
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false, code: '' });
  await f.until(f.power, p => p?.awake === false, 'the late answer');
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: false, code: '' });
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.deepEqual(f.audit(), [`pc_awake_failed:${tower}:off:no_answer`, `pc_awake_off:${tower}`]);
  // A late answer that says the PC refused leaves the record as it is, and what it says it holds is shown.
  const on = f.set(true);
  const second = await f.asked(ws);
  assert.equal((await on).status, 504);
  ws.json({ type: 'host.awake.result', requestId: second.requestId, enabled: false, code: 'request_failed' });
  await new Promise(resolve => setTimeout(resolve, 50));
  assert.equal((await f.power()).awake, false);
  // A Host that goes away ends the wait at once.
  const started = Date.now();
  const again = f.set(true);
  await f.asked(ws);
  ws.terminate();
  const gone = await again;
  assert.deepEqual([gone.status, gone.body.error.code], [504, 'pc_awake_no_answer']);
  assert.ok(Date.now() - started < 200, 'the wait ended with the channel, not with the timer');
  assert.deepEqual(f.audit(), [`pc_awake_failed:${tower}:off:no_answer`, `pc_awake_off:${tower}`, `pc_awake_failed:${tower}:on:no_answer`, `pc_awake_failed:${tower}:on:no_answer`]);
  await other.none(v => v.type === 'host.awake.set');
});

test('A Host from before host-awake-v1 shows no switch and is never asked; a broken field drops the hello', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello());
  const power = await f.until(f.power, p => p?.actions?.length === 2, 'the hello');
  assert.equal('awake' in power, false);
  const refused = await f.set(true);
  assert.deepEqual([refused.status, refused.body.error.code], [409, 'pc_awake_unavailable']);
  await ws.none(v => v.type === 'host.awake.set');
  ws.close();
  await f.until(f.power, p => p?.actions?.length === 0, 'the tower offline');
  const broken = await f.host('tower', hello({ protocol: 'host-awake-v1', enabled: 'yes' }));
  await new Promise(resolve => setTimeout(resolve, 100));
  assert.deepEqual((await f.power()).actions, [], 'a hello with a broken awake field announces nothing');
  broken.close();
});

test('Only a person the PC is assigned to, only a true or a false, only PUT', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello(told(false)));
  await f.until(f.power, p => p?.awake === false, 'the hello');
  const stranger = await f.set(true, 'bob');
  assert.deepEqual([stranger.status, stranger.body.error.code], [404, 'desktop_not_found']);
  for (const body of [{}, { enabled: 1 }, { enabled: 'true' }, { enabled: null }]) {
    const wrong = await f.client('PUT', `/desktops/${tower}/power/awake`, body);
    assert.deepEqual([wrong.status, wrong.body.error.code], [400, 'invalid_request'], JSON.stringify(body));
  }
  const extra = await f.client('PUT', `/desktops/${tower}/power/awake`, { enabled: true, forever: true });
  assert.equal(extra.status, 400);
  for (const method of ['GET', 'POST', 'DELETE']) {
    const refused = await f.client(method, `/desktops/${tower}/power/awake`, method === 'POST' ? { enabled: true } : undefined);
    assert.deepEqual([refused.status, refused.body.error.code], [405, 'method_not_allowed'], method);
  }
  const unknown = await f.set(true, 'alice', 'pc-00000000-0000-4000-8000-000000000000');
  assert.equal(unknown.status, 404);
  await ws.none(v => v.type === 'host.awake.set');
  assert.deepEqual(f.audit(), []);
});

test('The administrator sees what a PC that is on holds, and nothing for one that is off or whose Host cannot', async t => {
  const f = await fixture(t);
  const seen = async id => (await f.inventory()).desktops.find(d => d.id === id)?.awake;
  assert.equal(await seen(tower), null);
  const ws = await f.host('tower', hello(told(false)));
  await f.until(f.power, p => p?.awake === false, 'the hello');
  assert.equal(await seen(tower), false);
  const on = f.set(true);
  const request = await f.asked(ws);
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: true, code: '' });
  await on;
  assert.equal(await seen(tower), true);
  const old = await f.host('other', hello());
  await f.until(async () => (await f.inventory()).desktops.find(d => d.id === pcs.other.id)?.host?.connected, value => value === true, 'the other Host');
  assert.equal(await seen(pcs.other.id), null);
  ws.close(); await f.until(f.power, p => p?.actions?.length === 0, 'the tower offline');
  assert.equal(await seen(tower), null);
  old.close();
});

test('The administrator turns it on and off from the console: the same question to the Host, recorded with the administrator', async t => {
  const f = await fixture(t);
  const adminId = f.store.findUser('admin').id;
  const put = (enabled, id = tower, options) => f.admin('PUT', `/desktops/${id}/awake`, { enabled }, options);
  // Off, or a Host that cannot: nothing to change, and the Host is not asked.
  const early = await put(true);
  assert.equal(early.status, 409); assert.equal(early.body.error.code, 'pc_awake_unavailable');
  const ws = await f.host('tower', hello(told(false)));
  await f.until(f.power, p => p?.awake === false, 'the hello');
  const on = put(true);
  const request = await f.asked(ws);
  assert.equal(request.enabled, true);
  ws.json({ type: 'host.awake.result', requestId: request.requestId, enabled: true, code: '' });
  assert.deepEqual(await on, { status: 200, body: { ok: true, awake: true } });
  assert.equal((await f.power()).awake, true, 'the app sees the same');
  const off = put(false);
  const second = await f.asked(ws);
  ws.json({ type: 'host.awake.result', requestId: second.requestId, enabled: false, code: '' });
  assert.deepEqual(await off, { status: 200, body: { ok: true, awake: false } });
  const rows = f.store.auditLog().filter(row => row.event.startsWith('pc_awake'));
  assert.deepEqual(rows.map(row => `${row.event}:${row.subject}:${row.actor}`).sort(), [`pc_awake_off:${tower}:${adminId}`, `pc_awake_on:${tower}:${adminId}`]);
  // A refusal of the Host is a refusal here too, with its reason recorded.
  const refused = put(true);
  const third = await f.asked(ws);
  ws.json({ type: 'host.awake.result', requestId: third.requestId, enabled: false, code: 'request_failed' });
  const answer = await refused;
  assert.equal(answer.status, 409); assert.equal(answer.body.error.code, 'pc_awake_refused');
  assert.ok(f.audit().includes(`pc_awake_failed:${tower}:on:request_failed`));
  ws.close();
});

test('The console route: only an administrator with the CSRF token, only PUT, only a true or a false, only an approved PC', async t => {
  const f = await fixture(t);
  const ws = await f.host('tower', hello(told(false)));
  await f.until(f.power, p => p?.awake === false, 'the hello');
  const path = `/desktops/${tower}/awake`;
  assert.equal((await f.admin('PUT', path, { enabled: true }, { csrf: '' })).status, 403);
  assert.equal((await f.admin('PUT', path, { enabled: true }, { cookie: f.tokens.alice })).status, 401);
  for (const method of ['POST', 'DELETE']) assert.equal((await f.admin(method, path, { enabled: true })).status, 405, method);
  for (const wrong of [{}, { enabled: 'true' }, { enabled: 1 }, { enabled: null }, { enabled: true, extra: 1 }]) assert.equal((await f.admin('PUT', path, wrong)).status, 400, JSON.stringify(wrong));
  assert.equal((await f.admin('PUT', '/desktops/pc-00000000-0000-4000-8000-000000000000/awake', { enabled: true })).status, 404);
  await ws.none(v => v.type === 'host.awake.set');
  assert.deepEqual(f.audit(), []);
  ws.close();
});
