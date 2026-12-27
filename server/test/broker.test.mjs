import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, rm, readFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, dirname, basename, resolve } from 'node:path';
import { spawnSync } from 'node:child_process';
import { fileURLToPath } from 'node:url';
import { Store } from '../src/store.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { enrollFixtureHosts } from './fixtures/admin-assignment-input.mjs';

const password = 'Only-for-protocol-tests-42!';
async function fixture(t, options = {}) {
  const directory = await mkdtemp(join(tmpdir(), 'multitap-test-'));
  const store = new Store(join(directory, 'broker.sqlite'));
  const hashed = await hashPassword(password);
  store.addUser({ name: 'alice', displayName: 'Alice', passwordHash: hashed });
  store.addUser({ name: 'bobby', displayName: 'Bobby', passwordHash: hashed, role: 'admin' });
  // These auth fixtures are synchronized managed VMs, not unapproved local PCs.
  store.addDesktop({ id: 'office', name: 'Office', kind: 'vm', vmid: 701 });
  store.addDesktop({ id: 'private-vm', name: 'Private VM', kind: 'vm', vmid: 702 });
  store.syncProxmox([
    { vmid: 701, name: 'Office', node: 'fixture-pve', status: 'running' },
    { vmid: 702, name: 'Private VM', node: 'fixture-pve', status: 'running' }
  ], 'test-fixture');
  // The client list projects assigned VMs with approved (here offline) Hosts.
  enrollFixtureHosts(store, ['office', 'private-vm']);
  store.assign('alice', 'office'); store.assign('bobby', 'private-vm');
  const server = await buildServer({ store, publicOrigin: 'https://broker-tests.example', logger: { error: value => assert.fail(value) }, ...options });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const url = `http://127.0.0.1:${server.address().port}`;
  t.after(async () => {
    await new Promise(resolve => server.close(resolve));
    store.close();
    assert.equal(dirname(resolve(directory)), resolve(tmpdir()));
    assert.ok(basename(directory).startsWith('multitap-test-'));
    await rm(directory, { recursive: true });
  });
  async function call(path, { token, method = 'GET', data, raw, headers = {} } = {}) {
    const response = await fetch(url + path, { method, headers: { ...(data !== undefined || raw !== undefined ? { 'Content-Type': 'application/json' } : {}), ...(token ? { Authorization: `Bearer ${token}` } : {}), ...headers }, body: raw ?? (data === undefined ? undefined : JSON.stringify(data)) });
    return { status: response.status, headers: response.headers, body: await response.json() };
  }
  async function login(name = 'alice', secret = password) {
    return call('/api/v1/auth/login', { method: 'POST', data: { username: name, password: secret } });
  }
  return { store, directory, call, login, url };
}

test('Real HTTP authentication stores only password and token hashes', async t => {
  const f = await fixture(t);
  for (const name of ['alice', 'nobody']) {
    const result = await f.login(name, 'incorrect-password');
    assert.equal(result.status, 401); assert.equal(result.body.error.code, 'invalid_credentials');
  }
  const result = await f.login('ALICE');
  assert.equal(result.status, 200);
  assert.equal(result.body.user.username, 'alice');
  assert.match(result.body.sessionToken, /^[A-Za-z0-9_-]{43}$/);
  assert.equal(result.headers.get('cache-control'), 'no-store');
  const rows = f.store.db.prepare('SELECT * FROM sessions').all();
  assert.equal(rows.length, 1); assert.notEqual(rows[0].token_hash, result.body.sessionToken);
  assert.equal(JSON.stringify(f.store.inventory()).includes('password_hash'), false);
  assert.notEqual(f.store.findUser('alice').password_hash, password);
  assert.equal((await f.call('/api/v1/auth/me', { token: result.body.sessionToken })).status, 200);
  assert.equal((await f.call('/api/v1/desktops')).status, 401);
});

test('A sign-in records the platform the app names (X-Multitap-Client-Platform); a repeated or unknown value is not taken', async t => {
  const f = await fixture(t);
  const pc = { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': 'interactive-v1' };
  const signIn = async headers => {
    const result = await f.call('/api/v1/auth/login', { method: 'POST', data: { username: 'bobby', password }, headers });
    assert.equal(result.status, 200, JSON.stringify(result.body));
    const { platform } = f.store.db.prepare('SELECT platform FROM usage_logins ORDER BY id DESC LIMIT 1').get();
    assert.equal((await f.call('/api/v1/auth/logout', { method: 'POST', token: result.body.sessionToken, data: {} })).status, 200);
    return platform;
  };
  assert.equal(await signIn({ ...pc, 'X-Multitap-Client-Platform': 'android' }), 'android', 'the Android app shares the Windows one-sign-in rule');
  assert.equal(await signIn({ ...pc, 'X-Multitap-Client-Platform': 'windows' }), 'windows');
  assert.equal(await signIn(pc), 'windows', 'a released app names nothing');
  assert.equal(await signIn({ 'X-Multitap-Client-Platform': 'android' }), 'android');
  assert.equal(await signIn({ ...pc, 'X-Multitap-Client-Platform': 'ios' }), 'windows');
  // Node joins a repeated header into one value with ", ": not one of the two names.
  assert.equal(await signIn({ ...pc, 'X-Multitap-Client-Platform': 'android, windows' }), 'windows');
});

test('A standard account sees only its assigned desktops; an administrator sees every registered desktop', async t => {
  const f = await fixture(t);
  const alice = (await f.login()).body.sessionToken;
  const bobby = (await f.login('bobby')).body.sessionToken;
  assert.deepEqual((await f.call('/api/v1/desktops', { token: alice })).body.desktops.map(d => d.id), ['office']);
  // 관리자는 모든 데스크톱 (2026-11-16): no assignment needed.
  assert.deepEqual((await f.call('/api/v1/desktops', { token: bobby })).body.desktops.map(d => d.id), ['office', 'private-vm']);
  assert.equal((await f.call('/api/v1/desktops/office', { token: bobby })).status, 200);
  // An administrator that becomes a standard account keeps only what was assigned to it; its own marks on
  // the other desktops go with the role.
  const user = f.store.addUser({ name: 'carol', passwordHash: await hashPassword(password) });
  f.store.assign('carol', 'private-vm');
  const devicePolicy = { drives: true, printers: false, usbDevices: false, smartCards: false, serialPorts: false };
  const clipboardPolicy = { textToRemote: false, textToLocal: true, filesToRemote: false, filesToLocal: false };
  f.store.updateAssignmentPolicy('carol', 'private-vm', { devicePolicy, clipboardPolicy }, 'test');
  const original = f.store.userAssignments(user);
  const standard = (await f.login('carol')).body.sessionToken;
  f.store.updateUser('carol', { role: 'admin' }, 'test');
  assert.equal((await f.call('/api/v1/desktops', { token: standard })).status, 401);
  for (const id of ['office', 'private-vm']) {
    assert.ok(Object.values(f.store.devicePolicy(user, id)).every(Boolean));
    assert.ok(Object.values(f.store.clipboardPolicy(user, id)).every(Boolean));
  }

  let carol = (await f.login('carol')).body.sessionToken;
  assert.deepEqual((await f.call('/api/v1/desktops', { token: carol })).body.desktops.map(d => d.id), ['office', 'private-vm']);
  assert.equal((await f.call('/api/v1/desktops/office/favorite', { token: carol, method: 'PUT', data: { favorite: true } })).status, 200);
  assert.equal((await f.call('/api/v1/desktops', { token: carol })).body.desktops.find(d => d.id === 'office').favorite, true);
  assert.deepEqual(f.store.userAssignments(f.store.findUser('carol').id).map(a => a.desktopId), ['private-vm'], 'a mark is not an assignment');
  f.store.updateUser('carol', { role: 'user' }, 'test');
  assert.equal((await f.call('/api/v1/desktops', { token: carol })).status, 401);
  carol = (await f.login('carol')).body.sessionToken;
  assert.deepEqual((await f.call('/api/v1/desktops', { token: carol })).body.desktops.map(d => d.id), ['private-vm']);
  assert.equal((await f.call('/api/v1/desktops/office', { token: carol })).status, 404);
  assert.deepEqual(f.store.userAssignments(user), original);
  assert.deepEqual(f.store.devicePolicy(user, 'private-vm'), devicePolicy);
  assert.deepEqual(f.store.clipboardPolicy(user, 'private-vm'), clipboardPolicy);
  assert.equal(Object.values(f.store.devicePolicy(user, 'office')).some(Boolean), false);
  assert.equal(Object.values(f.store.clipboardPolicy(user, 'office')).some(Boolean), false);
  assert.equal((await f.call('/api/v1/desktops/office/connect', { token: carol, method: 'POST' })).status, 404);

  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM assignments WHERE via_admin=1').get().n, 0);
  for (const path of ['/api/v1/desktops/private-vm', '/api/v1/desktops/missing']) assert.equal((await f.call(path, { token: alice })).status, 404);
  assert.equal((await f.call('/api/v1/desktops/private-vm/connect', { token: alice, method: 'POST' })).status, 404);
  const own = await f.call('/api/v1/desktops/office/connect', { token: alice, method: 'POST' });
  assert.equal(own.status, 409); assert.equal(own.body.error.code, 'host_not_registered');
  for (const method of ['POST', 'PUT', 'DELETE']) assert.equal((await f.call('/api/v1/desktops', { token: alice, method, data: { id: 'intruder' } })).status, 404);
  assert.equal(f.store.inventory().desktops.length, 2);
});

test('Assignment revocation and inventory removal affect existing sessions immediately', async t => {
  const f = await fixture(t); const token = (await f.login()).body.sessionToken;
  f.store.revoke('alice', 'office');
  assert.deepEqual((await f.call('/api/v1/desktops', { token })).body.desktops, []);
  assert.equal((await f.call('/api/v1/desktops/office', { token })).status, 404);
  f.store.assign('alice', 'office');
  // Managed VMs ignore the retired enabled flag; an authoritative inventory
  // removal makes the assignment unavailable without silently deleting it.
  f.store.syncProxmox([{ vmid: 702, name: 'Private VM', node: 'fixture-pve', status: 'running' }], 'test-fixture');
  assert.equal((await f.call('/api/v1/desktops/office/connect', { token, method: 'POST' })).status, 404);
});

test('Logout, password reset and account disable revoke sessions', async t => {
  const f = await fixture(t); const token = (await f.login()).body.sessionToken;
  assert.equal((await f.call('/api/v1/auth/logout', { token, method: 'POST' })).status, 200);
  assert.equal((await f.call('/api/v1/auth/me', { token })).status, 401);
  const second = (await f.login()).body.sessionToken;
  f.store.changePassword('alice', await hashPassword('Replacement-test-password-7!'));
  assert.equal((await f.call('/api/v1/auth/me', { token: second })).status, 401);
  assert.equal((await f.login()).status, 401);
  const third = (await f.login('alice', 'Replacement-test-password-7!')).body.sessionToken;
  f.store.setUserEnabled('alice', false);
  assert.equal((await f.call('/api/v1/auth/me', { token: third })).status, 401);
  assert.equal((await f.login('alice', 'Replacement-test-password-7!')).status, 401);
});

test('A short actual session expires without a mocked clock', async t => {
  const f = await fixture(t, { sessionTtlMs: 100 });
  const token = (await f.login()).body.sessionToken;
  await new Promise(resolve => setTimeout(resolve, 140));
  assert.equal((await f.call('/api/v1/auth/me', { token })).status, 401);
});

test('Renewal slides the same token forward, within an absolute maximum lifetime', async t => {
  // The clock is moved by the test: on a slow machine a sign-in this short was over before its renewal was asked for.
  t.mock.timers.enable({ apis: ['Date'], now: Date.now() });
  const f = await fixture(t, { sessionTtlMs: 400, sessionMaxLifetimeMs: 700 });
  const login = await f.login(); const token = login.body.sessionToken;
  const created = f.store.db.prepare('SELECT created_at FROM sessions').get().created_at;
  assert.equal(Date.parse(login.body.expiresAt), created + 400);
  t.mock.timers.tick(250);
  const renewed = await f.call('/api/v1/auth/renew', { token, method: 'POST' });
  assert.equal(renewed.status, 200); assert.equal(renewed.headers.get('cache-control'), 'no-store');
  assert.equal(Date.parse(renewed.body.expiresAt), created + 650);
  // How long is left, for a PC whose clock is off.
  for (const body of [login.body, renewed.body]) assert.ok(body.expiresInMs > 0 && body.expiresInMs <= 400, String(body.expiresInMs));
  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM sessions').get().n, 1, 'renewal rotates nothing');
  t.mock.timers.tick(250); // past the original expiry
  assert.equal((await f.call('/api/v1/auth/me', { token })).status, 200);
  t.mock.timers.tick(100);
  const capped = await f.call('/api/v1/auth/renew', { token, method: 'POST' });
  assert.equal(capped.status, 200);
  assert.equal(Date.parse(capped.body.expiresAt), created + 700, 'never past the absolute maximum');
  t.mock.timers.tick(100);
  const gone = await f.call('/api/v1/auth/renew', { token, method: 'POST' });
  assert.equal(gone.status, 401); assert.equal(gone.body.error.code, 'session_expired');
});

test('Renewal needs a valid client session and honours revocation', async t => {
  const f = await fixture(t);
  assert.equal((await f.call('/api/v1/auth/renew', { method: 'POST' })).status, 401);
  assert.equal((await f.call('/api/v1/auth/renew', { token: 'A'.repeat(43), method: 'POST' })).status, 401);
  const token = (await f.login()).body.sessionToken;
  assert.equal((await f.call('/api/v1/auth/renew', { token })).status, 405);
  assert.equal((await f.call('/api/v1/auth/renew', { token, method: 'POST', data: { x: 1 } })).status, 400);
  f.store.setUserEnabled('alice', false);
  assert.equal((await f.call('/api/v1/auth/renew', { token, method: 'POST' })).status, 401);
  f.store.setUserEnabled('alice', true);
  const again = (await f.login()).body.sessionToken;
  f.store.changePassword('alice', await hashPassword('Replacement-test-password-7!'));
  assert.equal((await f.call('/api/v1/auth/renew', { token: again, method: 'POST' })).status, 401);
});

test('Malformed, oversized and excessive login requests are rejected', async t => {
  const f = await fixture(t, { loginLimit: 2 });
  assert.equal((await f.call('/api/v1/auth/login', { method: 'POST', raw: '{' })).status, 400);
  assert.equal((await f.call('/api/v1/auth/login', { method: 'POST', raw: JSON.stringify({ data: 'x'.repeat(9000) }) })).status, 413);
  assert.equal((await f.call('/api/v1/auth/login', { method: 'POST', data: { username: 'alice', password, role: 'admin' } })).status, 400);
  await f.login('alice', 'bad'); await f.login('alice', 'bad');
  const limit = await f.login(); assert.equal(limit.status, 429); assert.equal(limit.headers.get('retry-after'), '60');
  assert.equal((await f.call('/api/v1/auth/login', { method: 'POST', data: { username: 'bobby', password }, headers: { Origin: 'https://untrusted.example' } })).status, 403);
});

test('Server-only CLI changes persist and authenticate over HTTP', async t => {
  const f = await fixture(t);
  const admin = fileURLToPath(new URL('../src/admin.mjs', import.meta.url));
  const run = (args, input = '') => spawnSync(process.execPath, [admin, ...args], { env: { ...process.env, MULTITAP_DATA_DIR: f.directory }, input, encoding: 'utf8' });
  const result = run(['user-add', 'charlie', '--password-stdin'], password + '\n');
  assert.equal(result.status, 0, result.stderr); assert.equal(result.stdout.includes(password), false);
  assert.equal(run(['assign', 'charlie', 'office']).status, 0);
  const login = await f.login('charlie'); assert.equal(login.status, 200);
  assert.deepEqual((await f.call('/api/v1/desktops', { token: login.body.sessionToken })).body.desktops.map(d => d.id), ['office']);
  const otherConnection = new Store(join(f.directory, 'broker.sqlite'));
  assert.equal(otherConnection.findUser('charlie').username, 'charlie');
  otherConnection.close();
  const raw = await readFile(join(f.directory, 'broker.sqlite-wal'));
  assert.equal(raw.includes(Buffer.from(password)), false);
});

test('The CLI turns a local PC off and on; for a VM, where nothing would change, it says so and answers no ok', async t => {
  const f = await fixture(t), admin = fileURLToPath(new URL('../src/admin.mjs', import.meta.url));
  const run = (...args) => spawnSync(process.execPath, [admin, ...args], { env: { ...process.env, MULTITAP_DATA_DIR: f.directory }, encoding: 'utf8' });
  const enabled = id => f.store.db.prepare('SELECT enabled FROM desktops WHERE id=?').get(id).enabled, switched = id => f.store.auditLog().filter(row => row.subject === id && /^desktop_(?:dis|en)abled$/.test(row.event)).length;
  f.store.addDesktop({ id: 'home-pc', name: 'Home PC', kind: 'pc' });
  for (const [command, value] of [['desktop-disable', 0], ['desktop-enable', 1]]) {
    const pc = run(command, 'home-pc'); assert.equal(pc.status, 0, pc.stderr); assert.deepEqual(JSON.parse(pc.stdout), { ok: true, command }); assert.equal(enabled('home-pc'), value);
    const vm = run(command, 'office'); assert.equal(vm.status, 1); assert.equal(vm.stdout, ''); assert.match(JSON.parse(vm.stderr).error, /^A VM cannot be turned off or on here: .* revoke; .* remove its Host in the admin console\.$/);
  }
  assert.deepEqual([enabled('office'), switched('office'), switched('home-pc')], [1, 0, 2]);
  assert.equal(JSON.parse(run('desktop-disable', 'nowhere').stderr).error, 'desktop_not_found');
});
