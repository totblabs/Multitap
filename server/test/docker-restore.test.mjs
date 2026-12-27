// console-restore-v1 on the server's side (src/docker-restore.mjs): what the
// restore client of a Docker server does before the machine's helper takes
// over, the request it leaves there, and what it tells of the helper's states.
// The helper is this test, which writes what deploy/docker/multitap writes;
// docker-console-restore.test.mjs runs the two together. The last two tests
// have the real routes, the backup service and the admission fence around it.
import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdirSync, writeFileSync, readFileSync, existsSync, readdirSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { randomUUID } from 'node:crypto';
import { DockerConsoleRestore, decodeConsoleRestore, selectDockerRestore } from '../src/docker-restore.mjs';
import { applyConsoleStaged, checkConsoleStaged } from '../src/restore-cli.mjs';
import { buildServer, VERSION } from '../src/http.mjs';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { hashPassword } from '../src/security.mjs';
import { writeBackup } from '../src/backup-format.mjs';
import { snapshotDatabase, sanitizeSnapshot } from '../src/backup-database.mjs';
import { seedServer, temporaryDirectory } from './backup-fixture.mjs';

// The request the helper accepts, exactly (deploy/docker/multitap console_restore).
const helperRequest = /^\{"schema":1,"operationId":"([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})","fromVersion":"([0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6})","database":\{"sha256":"([0-9a-f]{64})","size":([1-9][0-9]{2,14})\},"vault":\{"sha256":"([0-9a-f]{64})"\},"schemaVersion":([1-9][0-9]{0,5})\}$/;
const iso = ms => new Date(ms).toISOString().replace(/\.\d{3}Z$/, 'Z');
// What http.mjs reports to whoever holds the fence.
const report = ({ sessions = 0, consoles = 0, settings = 0, hostUpdates = 0, power = 0, clipboard = 0, fence = true } = {}) => ({ protocol: 'server-access-activity-v1', fence, connections: { people: sessions + consoles, sessions, consoles },
  activity: { protocol: 'activity-v1', sessions: { total: sessions, stream: sessions, attached: sessions, tickets: 0 },
    channels: { clipboard, clipboardTransfers: 0, drive: 0, driveShares: 0, driveRequests: 0, usb: 0, usbDevices: 0, print: 0, printTransfers: 0 },
    operations: { display: settings + consoles, sessionCleanup: 0, hostUpdates, power }, hosts: { connected: 0 }, live: { channels: 0 }, sinceActivityMs: 1000, uptimeMs: 5000 } });

// The folder a machine shares with its server, and what its helper writes there.
function shared(t) {
  const dir = temporaryDirectory(t, 'multitap-docker-restore-'), state = name => join(dir, 'state', name), request = join(dir, 'request', 'restore.json');
  for (const name of ['request', 'state']) mkdirSync(join(dir, name));
  const m = { dir, consoleDir: dir.replaceAll('\\', '/'), now: Date.now(),
    helper: (commands = ['update', 'restore']) => writeFileSync(state('helper.json'), JSON.stringify({ schema: 1, protocol: 'console-update-v1', commands }) + '\n'),
    noHelper: () => rmSync(state('helper.json')),
    request: () => existsSync(request) ? readFileSync(request, 'utf8') : null,
    take: () => { const text = m.request(); rmSync(request); return text; },
    says: (operationId, how, errorCode = null) => writeFileSync(state('restore.json'), JSON.stringify({ schema: 1, operationId, state: how, errorCode, startedAt: iso(m.now), updatedAt: iso(m.now) }) + '\n') };
  m.helper();
  return m;
}
// A restore client there, on a clock of its own. Each look at the server takes the next of `reports`; the last one stays.
function machine(t, { reports = [{}] } = {}) {
  const m = Object.assign(shared(t), { now: Date.parse('2026-12-27T01:00:00.000Z'), ended: 0, seen: [], updating: false });
  const hooks = { activity: () => report(reports.length > 1 ? reports.shift() : reports[0]), endConnections: () => { m.ended++; return m.whenEnding?.() ?? { protocol: 'server-access-connections-v1', fence: true }; } };
  m.make = () => {
    const restore = new DockerConsoleRestore({ consoleDir: m.consoleDir, currentVersion: '1.2.117', otherBusy: () => m.updating, now: () => m.now, sleep: async ms => { m.seen.push(restore.view()); m.now += ms; } });
    restore.attach(hooks); return restore;
  };
  m.restore = m.make();
  m.order = change => ({ operationId: randomUUID(), database: { sha256: 'a'.repeat(64), size: 4096 }, vault: { sha256: 'b'.repeat(64) }, schemaVersion: 19, confirm: true, ...change });
  m.apply = (order, fence = { operationId: order.operationId }) => m.restore.apply(order, { fence });
  // Asked for, and the request is there.
  m.ask = async () => { const { operationId } = await m.apply(m.order()); await m.restore.task; assert.deepEqual(m.restore.view(), { operationId, state: 'applying', busy: true }); assert.ok(m.request()); return operationId; };
  return m;
}
const refused = (status, code) => error => error.status === status && error.code === code;

test('only a Docker server that is its own to restart, with the folder of the machine\'s helper, restores this way, and only while a helper there does it', t => {
  const m = shared(t), config = { deploymentKind: 'docker', consoleUpdateDir: m.consoleDir, selfAccess: {}, updateSocket: null };
  for (const change of [{ updateSocket: '/run/multitap/updater.sock' }, { deploymentKind: 'systemd' }, { consoleUpdateDir: null }, { selfAccess: null }]) assert.equal(selectDockerRestore({ ...config, ...change }, '1.2.117'), null, JSON.stringify(change));
  let installing = false;
  const restore = selectDockerRestore(config, '1.2.117', { serverUpdate: { installing: () => installing } });
  assert.ok(restore instanceof DockerConsoleRestore); assert.equal(restore.ready(), true);
  assert.equal(restore.otherBusy(), false); installing = true; assert.equal(restore.otherBusy(), true);
  m.helper(['update']); assert.equal(restore.ready(), false, 'a helper from before this');
  m.helper(); assert.equal(restore.ready(), true); m.noHelper(); assert.equal(restore.ready(), false);
  assert.throws(() => new DockerConsoleRestore({ consoleDir: '', currentVersion: '1.2.117' }), /invalid_console_update_dir/);
  assert.throws(() => new DockerConsoleRestore({ consoleDir: m.consoleDir, currentVersion: 'dev' }), /restore_version_invalid/);
});

test('only what the helper writes in its exact form is read', () => {
  const good = { schema: 1, operationId: randomUUID(), state: 'applying', errorCode: null, startedAt: '2026-12-27T01:00:00Z', updatedAt: '2026-12-27T01:00:05Z' };
  assert.deepEqual(decodeConsoleRestore(JSON.stringify(good)), good);
  // A request it could not read has no operation, and says so.
  assert.ok(decodeConsoleRestore(JSON.stringify({ ...good, operationId: '', state: 'failed', errorCode: 'restore_command_invalid' })));
  for (const change of [{ schema: 2 }, { state: 'waiting_idle' }, { state: 'copying' }, { operationId: 'x' }, { operationId: null }, { errorCode: 'update_failed' }, { errorCode: 'restore_<b>' }, { startedAt: 'yesterday' }, { updatedAt: '2026-13-27T01:00:00Z' }, { more: 1 }])
    assert.equal(decodeConsoleRestore(JSON.stringify({ ...good, ...change })), null, JSON.stringify(change));
  for (const text of ['', 'null', '[]', '{"schema":1', JSON.stringify(JSON.stringify(good))]) assert.equal(decodeConsoleRestore(text), null, text);
});

test('what the server has under way ends first, then the connections are ended, and then one request is there in the form the helper reads', async t => {
  const m = machine(t, { reports: [{ hostUpdates: 1 }, { settings: 2, power: 1, sessions: 1 }, { sessions: 3, consoles: 1 }, { sessions: 3, consoles: 1 }, { clipboard: 1 }, {}, {}] }), order = m.order(), from = m.now;
  assert.deepEqual(await m.apply(order), { accepted: true, operationId: order.operationId, state: 'waiting_idle' });
  await assert.rejects(m.apply(m.order()), refused(409, 'restore_busy'));
  await m.restore.task;
  // Waited for, and named: a connection holds nothing back.
  const waiting = { operationId: order.operationId, state: 'waiting_idle', waitUntil: new Date(from + 120000).toISOString(), busy: true };
  assert.deepEqual(m.seen[0], { ...waiting, blockers: [{ code: 'restore_host_updates_busy', count: 1 }] });
  assert.deepEqual(m.seen[1], { ...waiting, blockers: [{ code: 'restore_desktop_settings_busy', count: 2 }, { code: 'restore_power_busy', count: 1 }] });
  assert.equal(m.ended, 2, 'as long as one is open, and never while something is under way');
  const text = m.request(), match = text.trimEnd().match(helperRequest);
  assert.ok(match, text); assert.deepEqual(match.slice(1), [order.operationId, '1.2.117', order.database.sha256, '4096', order.vault.sha256, '19']); assert.ok(text.length < 1024);
  assert.deepEqual(readdirSync(join(m.dir, 'request')), ['restore.json'], 'no temporary file left beside it');
  assert.deepEqual(await m.restore.status(), { protocol: 'server-restore-v1', supported: true, operationId: order.operationId, state: 'applying', busy: true });
});

test('a restore that cannot be asked for says why, and leaves no request behind', async t => {
  const cases = [
    ['restore_idle_timeout', { reports: [{ power: 1 }] }],
    ['restore_activity_changed', { reports: [{}, { hostUpdates: 1 }] }],
    ['restore_connections_busy', { reports: [{}, { sessions: 1 }] }],
    ['restore_fence_lost', { reports: [{ fence: false }] }],
    ['restore_fence_lost', { reports: [{}, { sessions: 1 }], whenEnding: () => ({}) }],
    ['restore_helper_unavailable', { reports: [{}, { sessions: 1 }, {}], whenEnding: m => { rmSync(join(m.dir, 'request'), { recursive: true }); } }],
  ];
  for (const [code, { reports, whenEnding }] of cases) {
    const m = machine(t, { reports }), { operationId } = m.order(); m.whenEnding = whenEnding && (() => whenEnding(m));
    await m.apply(m.order({ operationId })); await m.restore.task;
    const { completedAt, ...told } = m.restore.view();
    assert.deepEqual(told, { operationId, state: 'failed', errorCode: code, busy: false, ...(code === 'restore_idle_timeout' ? { blockers: [{ code: 'restore_power_busy', count: 1 }] } : {}) });
    assert.equal(completedAt, new Date(m.now).toISOString()); assert.equal(m.request(), null, code);
    if (existsSync(join(m.dir, 'request'))) assert.deepEqual(readdirSync(join(m.dir, 'request')), [], code);
  }
});

test('an order that is not whole, without its fence, beside another restore or an update, or without a helper is refused, and that is final', async t => {
  const m = machine(t), good = m.order();
  for (const change of [{ confirm: false }, { operationId: 'x' }, { database: { sha256: 'A'.repeat(64), size: 4096 } }, { database: { sha256: 'a'.repeat(64), size: 12 } }, { database: { sha256: 'a'.repeat(64) } }, { vault: { sha256: '../../etc/shadow' } }, { schemaVersion: 0 }, { path: '/etc' }])
    await assert.rejects(m.apply(m.order(change)), refused(400, 'restore_command_invalid'), JSON.stringify(change));
  for (const fence of [undefined, { operationId: randomUUID() }]) await assert.rejects(m.restore.apply(good, { fence }), refused(409, 'restore_fence_invalid'));
  m.updating = true; await assert.rejects(m.apply(good), refused(409, 'restore_busy')); m.updating = false;
  // The helper is still at the one before, which a page of the server before this process asked for.
  m.says(randomUUID(), 'health_check'); await assert.rejects(m.apply(good), refused(409, 'restore_busy')); m.says(randomUUID(), 'succeeded');
  m.noHelper(); await assert.rejects(m.apply(good), refused(409, 'restore_unavailable')); m.helper();
  assert.equal(m.request(), null); assert.equal((await m.apply(good)).accepted, true); await m.restore.task;
});

test('a request nobody comes for is taken back; one that was taken is the helper\'s, whatever it says and whenever', async t => {
  const m = machine(t), said = () => { const { completedAt, ...rest } = m.restore.view(); return rest; };
  const first = await m.ask();
  m.now += 29000; assert.equal(said().state, 'applying'); assert.ok(m.request());
  m.now += 1000; assert.deepEqual(said(), { operationId: first, state: 'failed', errorCode: 'restore_helper_unavailable', busy: false }); assert.equal(m.request(), null, 'it cannot start later on its own');
  // Taken at the last moment: the restore is under way, and the fence stays, until the helper says how it ended.
  const second = await m.ask(); m.take(); m.now += 31000;
  assert.deepEqual(said(), { operationId: second, state: 'applying', busy: true });
  m.says(second, 'health_check'); assert.deepEqual(said(), { operationId: second, state: 'health_check', busy: true });
  m.says(second, 'rolled_back', 'restore_health_failed'); assert.deepEqual(said(), { operationId: second, state: 'rolled_back', errorCode: 'restore_health_failed', busy: false });
  // Taken by a helper that ended before it had said anything.
  const third = await m.ask(); m.take(); m.now += 60000;
  assert.deepEqual(said(), { operationId: third, state: 'failed', errorCode: 'restore_interrupted', busy: false });
  // Taken by one that could not read it: that answer names no operation.
  const fourth = await m.ask(); m.now += 2000; m.take(); m.says('', 'failed', 'restore_command_invalid');
  assert.deepEqual(said(), { operationId: fourth, state: 'failed', errorCode: 'restore_command_invalid', busy: false });
  // An answer of that kind from before is not this one's.
  m.now += 5000; const fifth = await m.ask(); assert.deepEqual(said(), { operationId: fifth, state: 'applying', busy: true });
});

test('the helper\'s states are told as they are, also by the server that runs afterwards; an end for half an hour; a state that stands still is a restore that was cut off', async t => {
  const m = machine(t), operationId = await m.ask(); m.take();
  for (const how of ['applying', 'health_check']) for (const restore of [m.restore, m.make()]) { m.says(operationId, how); assert.deepEqual(restore.view(), { operationId, state: how, busy: true }); }
  for (const [how, code] of [['succeeded', null], ['rolled_back', 'restore_interrupted'], ['failed', 'restore_backup_failed'], ['recovery_required', 'restore_recovery_required']]) {
    m.says(operationId, how, code); const at = iso(m.now);
    for (const restore of [m.restore, m.make()]) assert.deepEqual(restore.view(), { operationId, state: how, ...(code ? { errorCode: code } : {}), completedAt: at, busy: false });
  }
  const next = m.make();
  m.now += 29 * 60000; assert.equal(next.view().state, 'recovery_required'); m.now += 2 * 60000; assert.deepEqual(next.view(), { state: 'idle', busy: false });
  m.says(operationId, 'applying'); m.now += 19 * 60000; assert.equal(next.view().busy, true);
  m.now += 60000; assert.deepEqual(next.view(), { operationId, state: 'failed', errorCode: 'restore_interrupted', busy: false });
  writeFileSync(join(m.dir, 'state', 'restore.json'), 'half a li'); assert.deepEqual(next.view(), { state: 'idle', busy: false });
});

// ---- the real routes, backup service and fence around it --------------------
const origin = 'https://vdi-b.fixture.example', password = { a: 'Owner-of-server-A-71!', b: 'Owner-of-server-B-82!' }, passphrase = 'a backup password of A 7!';
async function site(t, { pickupMs = 30000 } = {}) {
  // Hooks run in the order they were registered: the server is closed before its folder goes.
  const s = { restarts: 0, cookie: '', csrf: '' }; t.after(() => s.stop?.());
  const m = shared(t), root = temporaryDirectory(t, 'multitap-docker-restore-site-'), data = join(root, 'data'), a = join(root, 'a'), snapshot = join(root, 'snapshot.sqlite'), file = join(root, 'a.mtbk');
  for (const path of [data, a]) mkdirSync(path);
  // Server A's backup file, as its console made it; server B is the one that runs here.
  const from = seedServer(a, { seed: 'a', passwordHash: await hashPassword(password.a) });
  await snapshotDatabase(from.store.db, snapshot); sanitizeSnapshot(snapshot); const key = Buffer.from(from.vault.key); from.store.close();
  await writeBackup({ passphrase, createdAt: '2026-11-10T07:30:00.000Z', serverVersion: VERSION, kdf: { name: 'scrypt', N: 32768, r: 8, p: 1 }, databasePath: snapshot, outputPath: file,
    manifest: { schema: 1, origin: 'https://vdi-a.fixture.example', deploymentKind: 'docker', database: { schemaVersion: 19 }, vaultKey: key.toString('base64'), serverAccess: null, excluded: [] } });
  const seeded = seedServer(data, { seed: 'b', passwordHash: await hashPassword(password.b) }); seeded.store.db.prepare('UPDATE power_tasks SET active=0').run(); seeded.store.close();
  s.start = async () => {
    s.store = new Store(join(data, 'broker.sqlite')); s.restore = new DockerConsoleRestore({ consoleDir: m.consoleDir, currentVersion: VERSION, pollMs: 5, pickupMs });
    s.server = await buildServer({ store: s.store, vault: Vault.open(join(data, 'vault.key')), publicOrigin: origin, deploymentKind: 'docker', backupDir: join(data, 'backup-work'), restoreClient: s.restore, restartServer: () => { s.restarts++; },
      accessClient: { status: async () => ({ protocol: 'server-access-v1', managed: true, applySupported: true, deploymentKind: 'docker', revision: 'c'.repeat(64), config: null, pendingConfig: null, state: 'idle', operationId: null }) },
      proxmox: { call: async () => ({}) }, logger: { error: () => {} }, backupOptions: { afterRestoreDelayMs: 0 } });
    await new Promise(resolve => s.server.listen(0, '127.0.0.1', resolve)); s.running = true;
  };
  s.stop = async () => { if (!s.running) return; s.running = false; await new Promise(resolve => s.server.close(resolve)); s.store.close(); };
  s.call = async (path, method = 'GET', body) => {
    const response = await fetch(`http://127.0.0.1:${s.server.address().port}/api/v1/admin${path}`, { method, headers: { Cookie: s.cookie, ...(method === 'GET' ? {} : { Origin: origin, 'X-CSRF-Token': s.csrf, 'Content-Type': 'application/json' }) }, body: body && JSON.stringify(body) });
    const value = await response.json(); return { status: response.status, body: value, code: value?.error?.code, headers: response.headers };
  };
  s.login = async (username, secret) => { const response = await s.call('/login', 'POST', { username, password: secret }); if (response.status === 200) { s.cookie = response.headers.get('set-cookie').split(';')[0]; s.csrf = response.body.csrfToken; } return response.status; };
  // The file uploaded and looked into, and the restore asked for.
  s.ask = async () => {
    const bytes = readFileSync(file), { uploadId, chunkBytes } = (await s.call('/backup/restore/upload', 'POST', { size: bytes.length })).body;
    for (let offset = 0; offset < bytes.length; offset += chunkBytes) assert.equal((await s.call('/backup/restore/upload/' + uploadId, 'PUT', { offset, data: bytes.subarray(offset, offset + chunkBytes).toString('base64') })).status, 200);
    assert.equal((await s.call('/backup/restore/inspect', 'POST', { uploadId, passphrase })).status, 200);
    const accepted = await s.call('/backup/restore/apply', 'POST', { uploadId, confirm: true, password: password.b });
    assert.equal(accepted.status, 202, JSON.stringify(accepted.body)); await s.restore.task;
    return accepted.body.operationId;
  };
  await s.start(); assert.equal(await s.login('ownerb', password.b), 200);
  return { s, m, data };
}
const until = async (what, ms = 10000) => { for (const end = Date.now() + ms; ;) { if (what()) return true; if (Date.now() > end) return false; await new Promise(resolve => setTimeout(resolve, 20)); } };
const events = store => store.db.prepare("SELECT event,actor,subject FROM audit_events WHERE event LIKE 'backup_restore%' ORDER BY id").all().map(row => [row.event, row.subject]);

test('a restore from the console of a Docker server: nothing else starts meanwhile, and the server that runs afterwards has the backup\'s accounts and says how it went', async t => {
  const { s, m, data } = await site(t);
  assert.deepEqual((({ supported, state, command }) => ({ supported, state, command }))((await s.call('/backup')).body.restore), { supported: true, state: 'idle', command: undefined });
  const operationId = await s.ask(), text = m.request(), [, asked, version, databaseHash, size, vaultHash, schema] = text.trimEnd().match(helperRequest);
  assert.deepEqual([asked, version], [operationId, VERSION]);
  // What it asks for is what lies in the staging folder, and this release's own restore code takes it.
  const order = { data, operationId, database: { sha256: databaseHash, size: Number(size) }, vault: { sha256: vaultHash }, schemaVersion: Number(schema) };
  assert.deepEqual(await checkConsoleStaged(order), { operationId });
  // The fence: no restart, no power or display action, no connection, no second restore. Looking on is allowed.
  assert.equal(s.server.accessRuntime.blocked, true);
  assert.equal((await s.call('/server-restart', 'POST', { confirm: true })).code, 'server_access_pending'); assert.equal(s.restarts, 0);
  for (const path of ['/desktops/pve-101/power', '/desktops/pve-101/display']) assert.equal((await s.call(path, 'POST', {})).code, 'server_access_pending', path);
  assert.throws(() => s.server.relay.assertAccessAdmission(), refused(409, 'server_access_pending'));
  assert.equal((await s.call('/backup/restore/upload', 'POST', { size: 4096 })).code, 'restore_busy');
  const during = (await s.call('/backup')).body.restore; assert.deepEqual([during.operationId, during.state, during.busy], [operationId, 'applying', true]);
  // The helper takes it, stops the server, puts the files in place and starts it.
  m.take(); m.now = Date.now(); m.says(operationId, 'applying'); await s.stop();
  assert.deepEqual(await applyConsoleStaged(order), { operationId });
  m.says(operationId, 'health_check'); await s.start();
  assert.equal((await s.call('/backup')).status, 401, 'nobody of before is signed in'); assert.equal(await s.login('ownerb', password.b), 401); assert.equal(await s.login('ownera', password.a), 200);
  m.now = Date.now(); m.says(operationId, 'succeeded');
  const { restore, last, upload } = (await s.call('/backup')).body;
  assert.deepEqual([restore.supported, restore.state, restore.operationId, restore.busy], [true, 'succeeded', operationId, false]); assert.equal(upload, null);
  assert.deepEqual([last.operationId, last.actor, last.backup.origin, last.access], [operationId, 'ownerb', 'https://vdi-a.fixture.example', { state: 'kept' }]);
  assert.equal(s.server.accessRuntime.blocked, false); assert.deepEqual(readdirSync(join(data, 'backup-work', 'restore')), [], 'the unpacked backup is gone');
});

test('a helper that is gone in the middle: the request is taken back, the server says so and opens again', async t => {
  const { s, m } = await site(t, { pickupMs: 200 }), operationId = await s.ask();
  m.noHelper();
  assert.ok(await until(() => !s.server.accessRuntime.blocked), 'the fence opens by itself');
  assert.equal(m.request(), null); assert.deepEqual(events(s.store).slice(-1), [['backup_restore_failed', `${operationId}:restore_helper_unavailable`]]);
  assert.equal((await s.call('/server-restart', 'POST', { confirm: true })).status, 202, 'the sign-in is still good, and everything can be done again');
  const { restore, upload } = (await s.call('/backup')).body;
  assert.deepEqual([restore.supported, restore.state, restore.command, upload], [false, 'docker-command', 'sudo multitap restore', null]);
});
