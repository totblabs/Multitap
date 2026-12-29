import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { readFileSync } from 'node:fs';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { pruneStep } from '../src/retention.mjs';
import { UsageRecorder, usageLive, usageEvents, usageSummary, usageSummaryShared, noteLogin, noteClientReport, settleLogins, installUsage, dayStart, dayKey,
  usageRetentionMs, usageRetentionDays, usageRowsKept, usagePageSize, usageMaxRangeDays, usageAllEventsDays } from '../src/usage.mjs';
// For the tests of monitoring level 2 at the end of this file.
import { createServer } from 'node:http';
import { mkdtempSync, rmSync } from 'node:fs';
import { Relay } from '../src/relay.mjs';
import { usageTimeline, usageRoute, noteStreamPicture, noteStreamStats, usageStatsFreshMs, usageTimelineRows, usageTimelineOldOpen, usageAppLevel } from '../src/usage.mjs';
import { saveCarried, takeCarried, unknownFields } from '../src/session-carry.mjs';
import { devicePolicyKeys } from '../src/device-policy.mjs';
import { clipboardPolicyKeys } from '../src/clipboard-policy.mjs';
import { desktop as peerDesktop, machine as peerMachine, opening, resuming, returning, streaming, type, until as peerUntil } from './session-carry-peers.mjs';
import { requests as trackRequests, options as trackOptions, info as trackInfo } from './track-fixture.mjs';

// 모니터링 (src/usage.mjs): sign-in and connection history, its one-time
// backfill, the recorder the relay calls, the administrator reads and retention.
// Days are the broker's local days; the tests pin the zone.
process.env.TZ = 'Asia/Seoul';
const MIN = 60000, HOUR = 3600000, DAY = 86400000;
const at = (day, time = '00:00') => new Date(`${day}T${time}:00+09:00`).getTime();
const uuid = n => `00000000-0000-4000-8000-${String(n).padStart(12, '0')}`;
const hash = n => String(n).padStart(64, 'a');

function fixture() {
  const store = new Store(':memory:');
  for (const [name, role] of [['admin', 'admin'], ['alice', 'user'], ['bob', 'user']]) store.addUser({ name, passwordHash: 'fixture', role });
  store.syncProxmox([{ vmid: 149, node: 'n', name: '디자인 1', status: 'running' }, { vmid: 150, node: 'n', name: '개발 1', status: 'running' }], 'fixture');
  store.assign('alice', 'pve-149'); store.assign('bob', 'pve-150'); store.assign('alice', 'pve-150');
  // Both VMs have had their Host since long before the connections below (데스크톱별 counts from the registration).
  const host = (desktopId, createdAt) => { store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(desktopId); store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run('host-' + desktopId, desktopId, 'token-' + desktopId, desktopId, '00000000-0000-4000-8000-' + desktopId.slice(-3).padStart(12, '0'), '1.1.14', createdAt); };
  host('pve-149', Date.UTC(2026, 0, 1)); host('pve-150', Date.UTC(2026, 0, 1));
  const id = name => store.findUser(name).id;
  return { store, id, host };
}
// A relay as the recorder and the reads see it: the session map only.
const fakeRelay = () => ({ sessions: new Map() });
const relaySession = (f, n, account, desktopId, extra = {}) => ({ id: uuid(n), userId: f.id(account), desktopId, tokenHash: hash(n), mode: 'stream', ws: {}, streamReady: true, ...extra });
const connection = (store, n, userId, desktopId, start, end, extra = {}) => store.db.prepare(`INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at,end_reason,estimated)
  VALUES(?,?,?,?,'stream',?,?,?,?,?)`).run(uuid(n), userId, desktopId, extra.name ?? desktopId, start, end ?? extra.seen ?? start, end, end === null ? null : 'client_stopped', extra.estimated ?? 0);

test('a database of server 1.0.39 gains the usage tables, keeps its data and is backfilled once', async t => {
  const directory = await mkdtemp(join(tmpdir(), 'multitap-usage-migration-'));
  let store = null;
  t.after(async () => { try { store?.close(); } catch { /* already closed */ } await rm(directory, { recursive: true, force: true }); });
  const path = join(directory, 'broker.sqlite'), snapshot = JSON.parse(readFileSync(new URL('./fixtures/schema-1.0.39.json', import.meta.url), 'utf8'));
  const now = Date.now(), old = new DatabaseSync(path);
  for (const type of ['table', 'index']) for (const object of snapshot.objects) if (object.type === type && object.sql) old.exec(object.sql);
  old.exec(`PRAGMA user_version=${snapshot.userVersion}`);
  const user = (id, name, role) => old.prepare("INSERT INTO users(id,username,display_name,password_hash,role,created_at) VALUES(?,?,?,'kept-hash',?,1)").run(id, name, name, role);
  user('u-admin', 'owner', 'admin'); user('u-alice', 'alice', 'user'); user('u-bob', 'bob', 'user');
  old.prepare("INSERT INTO desktops(id,name,kind,description,os,created_at,pve_vmid) VALUES('pve-149','디자인 1','vm','','Windows',1,149)").run();
  old.prepare("INSERT INTO assignments(user_id,desktop_id) VALUES('u-alice','pve-149')").run();
  old.prepare("INSERT INTO hosts(id,desktop_id,token_hash,hostname,version,machine_uuid,created_at) VALUES('h-1','pve-149',?,'WIN','1.0.45','00000000-1234-1234-1234-000000000149',1)").run(hash(90));
  old.prepare("INSERT INTO settings(key,value) VALUES('hostless_assignments_cleanup','0')").run();
  const session = (n, userId, created, purpose, issuer) => old.prepare('INSERT INTO sessions(token_hash,user_id,created_at,expires_at,purpose,issuer) VALUES(?,?,?,?,?,?)').run(hash(n), userId, created, now + HOUR, purpose, issuer);
  session(1, 'u-alice', now - 2 * HOUR, 'client', 'windows-pc-v1'); session(2, 'u-admin', now - HOUR, 'admin', 'admin');
  const audit = (offset, event, actor, subject = '') => old.prepare('INSERT INTO audit_events(created_at,event,actor,subject) VALUES(?,?,?,?)').run(now - offset, event, actor, subject);
  audit(3 * DAY, 'login_succeeded', 'u-bob'); audit(3 * DAY - 2 * HOUR, 'logout', 'u-bob');          // paired: 2 hours
  audit(2 * DAY, 'login_succeeded', 'u-bob'); audit(2 * DAY - HOUR, 'client_idle_logout', 'u-bob');    // paired: idle
  audit(DAY, 'login_succeeded', 'u-bob');                                                              // never closed
  audit(5 * HOUR, 'client_login_replaced', 'u-alice', '1'); audit(5 * HOUR, 'login_succeeded', 'u-alice'); // an earlier sign-in of alice
  audit(2 * HOUR, 'login_succeeded', 'u-alice');                                                       // the live one (same instant as its session)
  audit(HOUR, 'login_succeeded', 'u-admin'); audit(4 * HOUR, 'login_failed', 'bob');                   // an administrator's is not told apart
  const report = (sequence, events) => old.prepare('INSERT INTO client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,1)')
    .run('u-alice', now - 20 * MIN, 'c'.repeat(32), sequence, JSON.stringify({ protocol: 'client-diagnostics-v1', runId: 'c'.repeat(32), sequence, version: '1.0.41', events }));
  const time = offset => new Date(now - offset).toISOString();
  report(1, [{ time: time(90 * MIN), event: 'streamReady', mode: 'stream', desktopId: 'pve-149', sessionId: uuid(7), values: { ok: true } }, { time: time(60 * MIN), event: 'streamStats', mode: 'stream', desktopId: 'pve-149', sessionId: uuid(7), values: { samples: 30 } }]);
  report(2, [{ time: time(30 * MIN), event: 'streamEnd', mode: 'stream', desktopId: 'pve-149', sessionId: uuid(7), values: {} }, { time: time(25 * MIN), event: 'streamStart', mode: 'stream', desktopId: 'pve-149', sessionId: uuid(8), code: 'host_offline', values: { ok: false } }]);
  old.close();

  store = new Store(path);
  assert.equal(store.db.prepare('PRAGMA user_version').get().user_version, 19, 'additive: the schema version stays, so server 1.0.39 can still open the file');
  assert.deepEqual(store.db.prepare('SELECT id,username,role,password_hash FROM users ORDER BY id').all().map(row => ({ ...row })), [['u-admin', 'owner', 'admin'], ['u-alice', 'alice', 'user'], ['u-bob', 'bob', 'user']].map(([id, username, role]) => ({ id, username, role, password_hash: 'kept-hash' })));
  assert.equal(store.db.prepare('SELECT count(*) n FROM assignments').get().n, 1); assert.equal(store.db.prepare('SELECT count(*) n FROM sessions').get().n, 2); assert.equal(store.db.prepare('SELECT count(*) n FROM audit_events').get().n, 10);
  const logins = () => store.db.prepare('SELECT user_id,started_at,ended_at,end_reason,estimated,source,platform,token_hash IS NOT NULL live FROM usage_logins ORDER BY started_at').all().map(row => ({ ...row }));
  const first = logins();
  assert.deepEqual(first.map(row => [row.user_id, now - row.started_at, row.ended_at === null ? null : now - row.ended_at, row.end_reason, row.estimated, row.source, row.live]), [
    ['u-bob', 3 * DAY, 3 * DAY - 2 * HOUR, 'logout', 1, 'audit', 0], ['u-bob', 2 * DAY, 2 * DAY - HOUR, 'session_idle_timeout', 1, 'audit', 0], ['u-bob', DAY, null, null, 0, 'audit', 0],
    ['u-alice', 5 * HOUR, null, null, 0, 'audit', 0], ['u-alice', 2 * HOUR, null, null, 0, 'server', 1]], 'user accounts only; the live sign-in once, from its session');
  assert.equal(first.at(-1).platform, 'windows');
  const connections = () => store.db.prepare('SELECT session_id,user_id,desktop_id,desktop_name,started_at,ended_at,estimated,client_version,source FROM usage_connections').all().map(row => ({ ...row }));
  assert.deepEqual(connections(), [{ session_id: uuid(7), user_id: 'u-alice', desktop_id: 'pve-149', desktop_name: '디자인 1', started_at: now - 90 * MIN, ended_at: now - 30 * MIN, estimated: 1, client_version: '1.0.41', source: 'client' }],
    'a reported connection from its first to its last report, marked estimated; a failed start is not one');
  assert.deepEqual(JSON.parse(store.setting('usage_backfill')), { at: JSON.parse(store.setting('usage_backfill')).at, liveLogins: 1, auditLogins: 4, clientConnections: 1 });
  store.close();
  store = new Store(path);
  assert.deepEqual(logins(), first, 'the next start changes nothing'); assert.equal(connections().length, 1);
  installUsage(store); assert.deepEqual(logins(), first);
});

test('every client sign-in is recorded from start to end, and an administrator sign-in is not', () => {
  const { store, id } = fixture(), alice = store.findUser('alice'), now = Date.now();
  const rows = () => store.db.prepare('SELECT user_id,started_at,ended_at,end_reason,estimated,issuer,platform,address,client_version,token_hash FROM usage_logins ORDER BY id').all().map(row => ({ ...row }));
  store.createSession(store.findUser('admin'), hash(1), now, HOUR, 'admin', { issuer: 'admin' });
  assert.deepEqual(rows(), []);
  store.createSession(alice, hash(2), now - 30 * MIN, HOUR, 'client', { issuer: 'legacy' });
  noteLogin(store, hash(2), { address: '203.0.113.7' }); noteLogin(store, hash(2), { address: 'unknown' }); noteLogin(store, 'not-a-hash', { address: '198.51.100.1' });
  noteClientReport(store, hash(2), id('alice'), { version: '1.0.28', events: [] }); noteClientReport(store, hash(2), id('bob'), { version: '9.9.9', events: [] }); noteClientReport(store, hash(2), id('alice'), { version: '<b>', events: [] });
  assert.deepEqual(rows(), [{ user_id: id('alice'), started_at: now - 30 * MIN, ended_at: null, end_reason: null, estimated: 0, issuer: 'legacy', platform: 'android', address: '203.0.113.7', client_version: '1.0.28', token_hash: hash(2) }]);
  store.logout(hash(2));
  let [row] = rows();
  assert.equal(row.end_reason, 'logout'); assert.equal(row.token_hash, null, 'the token hash goes with the sign-in'); assert.ok(row.ended_at >= now && row.ended_at <= Date.now() + 1, 'SQLite rounds to the nearest millisecond, so it may be half a millisecond ahead');
  // Idle sign-out and replacement name their reason in session_end_reasons.
  store.createSession(alice, hash(3), now, HOUR, 'client');
  store.transaction(() => { store.db.prepare('DELETE FROM sessions WHERE token_hash=?').run(hash(3)); store.db.prepare("INSERT INTO session_end_reasons(token_hash,user_id,reason,ended_at,retain_until) VALUES(?,?,'session_idle_timeout',?,?)").run(hash(3), id('alice'), now, now + DAY); });
  assert.equal(rows()[1].end_reason, 'session_idle_timeout');
  // An expired sign-in ends when it expired, whenever its row is removed.
  store.db.prepare('INSERT INTO sessions(token_hash,user_id,created_at,expires_at,purpose,issuer) VALUES(?,?,?,?,?,?)').run(hash(4), id('alice'), now - 3 * HOUR, now - HOUR, 'client', 'windows-pc-v1');
  store.db.prepare('INSERT INTO sessions(token_hash,user_id,created_at,expires_at,purpose,issuer) VALUES(?,?,?,?,?,?)').run(hash(5), id('alice'), now - 3 * HOUR, now - 2 * HOUR, 'client', 'browser-console');
  store.pruneReplacedSessions(now, 1); // removes one of the two expired rows
  settleLogins(store, now);
  const expired = rows().slice(2);
  assert.deepEqual(expired.map(entry => [entry.platform, now - entry.ended_at, entry.end_reason, entry.token_hash]), [['windows', HOUR, 'expired', null], ['web', 2 * HOUR, 'expired', null]]);
  // A password change, a disabled account or a deleted one leaves nothing running.
  store.createSession(alice, hash(6), now, HOUR, 'client');
  store.db.prepare('DELETE FROM sessions WHERE user_id=?').run(id('alice'));
  row = rows().at(-1); assert.equal(row.end_reason, 'ended'); assert.ok(row.ended_at >= now);
  store.db.prepare('DELETE FROM usage_logins WHERE id=(SELECT max(id) FROM usage_logins)').run();
  store.db.prepare("INSERT INTO usage_logins(user_id,token_hash,started_at) VALUES(?,?,?)").run(id('alice'), hash(7), now - HOUR); // no session row at all
  settleLogins(store, now);
  assert.deepEqual([rows().at(-1)].map(entry => [entry.end_reason, entry.estimated, entry.ended_at, entry.token_hash]), [['unknown', 1, now, null]]);
  store.db.prepare('DELETE FROM users WHERE id=?').run(id('alice'));
  assert.deepEqual(rows(), [], 'an account takes its history with it');
  store.close();
});

test('a connection is timed from the attached socket to the moment the relay lets go', () => {
  const f = fixture(), { store } = f, relay = fakeRelay();
  let clock = at('2026-11-10', '09:00');
  const usage = new UsageRecorder({ store, relay, now: () => clock });
  const rows = () => store.db.prepare('SELECT session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at,end_reason,estimated,platform,client_version,address FROM usage_connections ORDER BY id').all().map(row => ({ ...row }));
  store.createSession(store.findUser('alice'), hash(1), clock, DAY, 'client', { issuer: 'legacy' });
  store.db.prepare("UPDATE usage_logins SET issuer='windows-pc-v1',platform='windows'").run();
  noteLogin(store, hash(1), { address: '203.0.113.7' }); noteClientReport(store, hash(1), f.id('alice'), { version: '1.0.41', events: [] });
  const one = relaySession(f, 1, 'alice', 'pve-149');
  usage.ended(one, 'client_stopped'); assert.deepEqual(rows(), [], 'a ticket that never attached is not a connection');
  relay.sessions.set(one.id, one); usage.requested(one.id, '198.51.100.20'); usage.attached(one);
  clock += 5 * MIN; usage.attached(one); // session-resume-v1: the same connection on a new socket
  assert.deepEqual(rows(), [{ session_id: uuid(1), user_id: f.id('alice'), desktop_id: 'pve-149', desktop_name: '디자인 1', mode: 'stream', started_at: at('2026-11-10', '09:00'), last_seen_at: at('2026-11-10', '09:00'), ended_at: null, end_reason: null, estimated: 0, platform: 'windows', client_version: '1.0.41', address: '198.51.100.20' }]);
  usage.tick(); assert.equal(rows()[0].last_seen_at, clock);
  noteClientReport(store, hash(1), f.id('alice'), { version: '1.0.42', events: [{ sessionId: uuid(1) }, { sessionId: 'x' }] });
  clock += 55 * MIN; relay.sessions.delete(one.id); usage.ended(one, 'client_stopped'); usage.ended(one, 'client_stopped');
  assert.deepEqual(rows().map(row => [row.ended_at - row.started_at, row.end_reason, row.estimated, row.client_version]), [[HOUR, 'client_stopped', 0, '1.0.42']]);

  // The client vanished: the relay held the session for it and gave up later.
  const two = relaySession(f, 2, 'alice', 'pve-150', { touchInput: true, tokenHash: hash(1) });
  relay.sessions.set(two.id, two); usage.attached(two);
  clock += 20 * MIN; two.ws = null; two.detached = { reason: 'client_timeout', at: clock };
  clock += 15000; relay.sessions.delete(two.id); usage.ended(two, 'client_timeout');
  assert.deepEqual(rows().slice(1).map(row => [row.ended_at - row.started_at, row.end_reason, row.estimated, row.platform, row.address]), [[20 * MIN, 'client_timeout', 1, 'android', '203.0.113.7']], 'ends when it was lost, not when the wait ran out; marked estimated');

  // Released without a word to the recorder: its last heartbeat ends it.
  const three = relaySession(f, 3, 'bob', 'pve-150');
  relay.sessions.set(three.id, three); usage.attached(three);
  clock += 10 * MIN; usage.tick(); clock += 20000; relay.sessions.delete(three.id); clock += 20000; usage.tick(); clock += HOUR; usage.tick();
  assert.deepEqual(rows().slice(2).map(row => [row.ended_at - row.started_at, row.end_reason, row.estimated]), [[10 * MIN, 'unknown', 1]]);

  // The broker died with a connection open: the next start ends it at its last heartbeat.
  const four = relaySession(f, 4, 'bob', 'pve-150');
  relay.sessions.set(four.id, four); usage.attached(four); clock += 40 * MIN; usage.tick(); clock += 9000;
  const restarted = new UsageRecorder({ store, relay: fakeRelay(), now: () => clock + 6 * HOUR });
  restarted.recover();
  assert.deepEqual(rows().slice(3).map(row => [row.ended_at - row.started_at, row.end_reason, row.estimated]), [[40 * MIN, 'server_restart', 1]], 'six hours of downtime are not connected time');
  // A failing store never reaches the relay.
  const five = relaySession(f, 5, 'bob', 'pve-150');
  store.close();
  assert.doesNotThrow(() => { usage.attached(five); usage.ended(four, 'x'); usage.tick(); restarted.recover(); });
});

test('an Android sign-in is recorded as Android: named by the app, or told by its first touch connection', () => {
  const f = fixture(), { store } = f, relay = fakeRelay();
  const usage = new UsageRecorder({ store, relay, now: () => at('2026-11-10', '09:00') });
  const platform = n => store.db.prepare('SELECT platform FROM usage_logins WHERE token_hash=?').get(hash(n))?.platform;
  // A released Android app signs in under the Windows app's one-sign-in rule and names nothing.
  for (const [n, name] of [[1, 'alice'], [2, 'bob'], [3, 'admin']]) store.createSession(store.findUser(name), hash(n), at('2026-11-10', '08:00'), DAY, 'client', { issuer: 'windows-pc-v1', loginIntent: 'interactive-v1' });
  store.createSession(store.findUser('alice'), hash(4), at('2026-11-10', '08:00'), DAY, 'client', { issuer: 'browser-console' });
  assert.deepEqual([1, 2, 3, 4].map(platform), ['windows', 'windows', 'windows', 'web']);
  // Its touch connection tells; a mouse connection changes nothing.
  const touch = relaySession(f, 1, 'alice', 'pve-149', { touchInput: true });
  const mouse = relaySession(f, 2, 'bob', 'pve-150');
  for (const session of [touch, mouse]) { relay.sessions.set(session.id, session); usage.attached(session); }
  assert.deepEqual([1, 2].map(platform), ['android', 'windows']);
  assert.deepEqual(store.db.prepare('SELECT platform FROM usage_connections ORDER BY id').all().map(row => row.platform), ['android', 'windows']);
  // An app that names its platform at sign-in is recorded as it says; nothing else is taken.
  noteLogin(store, hash(3), { platform: 'android' }); assert.equal(platform(3), 'android');
  noteLogin(store, hash(3), { platform: 'windows' }); assert.equal(platform(3), 'windows');
  for (const value of ['linux', 'Android', ['android'], '', undefined]) noteLogin(store, hash(3), { platform: value });
  assert.equal(platform(3), 'windows');
  // A browser sign-in stays web whatever it says.
  noteLogin(store, hash(4), { platform: 'android' }); assert.equal(platform(4), 'web');
  store.close();
});

test('summary: connected time per account and desktop in local days, split at midnight, running ones up to now', async () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay();
  connection(store, 1, alice, 'pve-149', at('2026-11-08', '09:00'), at('2026-11-08', '12:30'), { name: '옛 이름' });
  connection(store, 2, alice, 'pve-149', at('2026-11-08', '23:00'), at('2026-11-09', '01:00'), { name: '디자인 1' });       // crosses midnight
  connection(store, 3, bob, 'pve-149', at('2026-11-09', '10:00'), at('2026-11-09', '10:20'));
  connection(store, 4, bob, 'pve-150', at('2026-11-07', '22:00'), at('2026-11-08', '00:30'), { estimated: 1 });             // began before the range
  connection(store, 5, bob, 'pve-150', at('2026-11-10', '08:00'), null, { seen: at('2026-11-10', '08:10') });                // running
  connection(store, 6, alice, 'pve-150', at('2026-11-10', '07:00'), null, { seen: at('2026-11-10', '07:05') });              // open, but the relay no longer has it
  connection(store, 7, alice, 'pve-150', at('2026-11-01', '07:00'), at('2026-11-01', '08:00'));                              // outside
  relay.sessions.set(uuid(5), { id: uuid(5), ws: {} });
  const login = (userId, time) => store.db.prepare('INSERT INTO usage_logins(user_id,started_at,ended_at,end_reason) VALUES(?,?,?,?)').run(userId, time, time + HOUR, 'logout');
  login(alice, at('2026-11-08', '08:55')); login(alice, at('2026-11-10', '06:59')); login(bob, at('2026-11-09', '09:59')); login(bob, at('2026-11-11', '09:00'));
  const now = at('2026-11-10', '09:00'), summary = await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-10' }, now);
  assert.deepEqual({ zone: summary.timeZone, offset: summary.utcOffsetMinutes, days: summary.days, truncated: summary.truncated, retentionDays: summary.retentionDays }, { zone: 'Asia/Seoul', offset: 540, days: ['2026-11-08', '2026-11-09', '2026-11-10'], truncated: false, retentionDays: 730 });
  const hours = list => list.map(value => value / HOUR);
  assert.deepEqual(summary.users.map(user => [user.account, user.logins, user.connections, user.connectedMs / MIN, hours(user.daily), user.dailyConnections, user.firstAt, user.lastAt, user.activeMs]), [
    ['alice', 2, 3, 335, [4.5, 1, 5 / 60], [2, 0, 1], new Date(at('2026-11-08', '08:55')).toISOString(), new Date(at('2026-11-10', '07:05')).toISOString(), null],
    ['bob', 1, 2, 110, [0.5, 20 / 60, 1], [0, 1, 1], new Date(at('2026-11-08', '00:00')).toISOString(), new Date(now).toISOString(), null]]);
  assert.deepEqual(summary.desktops.map(desktop => [desktop.desktopId, desktop.desktopName, desktop.connections, desktop.connectedMs / MIN, hours(desktop.daily), desktop.users]), [
    ['pve-149', 'pve-149', 3, 350, [4.5, 1 + 20 / 60, 0], [{ account: 'alice', connections: 2, connectedMs: 330 * MIN }, { account: 'bob', connections: 1, connectedMs: 20 * MIN }]],
    ['pve-150', 'pve-150', 2, 95, [0.5, 0, 1 + 5 / 60], [{ account: 'bob', connections: 1, connectedMs: 90 * MIN }, { account: 'alice', connections: 1, connectedMs: 5 * MIN }]]]);
  assert.equal('logins' in summary.desktops[0], false);
  assert.deepEqual([summary.totals.logins, summary.totals.connections, summary.totals.connectedMs / MIN, hours(summary.totals.daily)], [3, 5, 445, [5, 1 + 20 / 60, 1 + 5 / 60]]);
  // One day; an empty range; refused ranges.
  assert.deepEqual((await usageSummary(store, relay, { from: '2026-11-09', to: '2026-11-09' }, now)).users.map(user => [user.account, user.connectedMs / MIN, user.connections]), [['alice', 60, 0], ['bob', 20, 1]]);
  const empty = await usageSummary(store, relay, { from: '2026-10-01', to: '2026-10-07' }, now);
  assert.deepEqual([empty.users, empty.desktops, empty.totals.connectedMs, empty.days.length], [[], [], 0, 7]);
  for (const [from, to] of [['2026-11-10', '2026-11-09'], ['2026-02-30', '2026-03-01'], ['2026-1-1', '2026-01-02'], ['2025-01-01', '2026-06-01'], ['x', 'y']]) assert.equal(await usageSummary(store, relay, { from, to }, now), null, `${from}..${to}`);
  assert.equal((await usageSummary(store, relay, { from: '2025-11-10', to: '2026-11-10' }, now)).days.length, usageMaxRangeDays);
  // Read a few rows at a time with a pause between: the same sums, and the broker's other work runs in between.
  let pauses = 0;
  const chunked = await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-10' }, now, { chunk: 2, pause: async () => { pauses++; } });
  assert.deepEqual(chunked, summary); assert.ok(pauses >= 2, 'paused between chunks');
  // The shared read answers the same range once for a few seconds; a refused range is not kept as an answer for another.
  const shared = usageSummaryShared(store, relay, { from: '2026-11-08', to: '2026-11-10' });
  assert.equal(usageSummaryShared(store, relay, { from: '2026-11-08', to: '2026-11-10' }), shared); assert.notEqual(usageSummaryShared(store, relay, { from: '2026-11-09', to: '2026-11-10' }), shared);
  assert.equal((await shared).users.length, 2); assert.equal(await usageSummaryShared(store, relay, { from: 'x', to: 'y' }), null);
  assert.notEqual(usageSummaryShared(store, relay, { from: '2026-11-08', to: '2026-11-10' }, 0), shared, 'an expired answer is computed again');
  // Still running since just before the 31-day look-back: found, and counted once, for the whole day.
  connection(store, 8, bob, 'pve-150', at('2026-11-08') - 31 * DAY - 1, null); relay.sessions.set(uuid(8), { id: uuid(8), ws: {} });
  assert.deepEqual((await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-08' }, now)).users.map(user => [user.account, user.connectedMs / MIN]), [['bob', 30 + 24 * 60], ['alice', 270]]);
  assert.equal(dayStart('2026-11-10'), at('2026-11-10')); assert.equal(dayKey(at('2026-11-10', '23:59')), '2026-11-10'); assert.equal(dayStart('2026-11-10', 1), at('2026-11-11'));
  store.close();
});

test('events: a range of days newest first with per-account counts, one account or one desktop, in pages', () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay(), now = at('2026-11-10', '12:00');
  connection(store, 1, alice, 'pve-149', at('2026-11-10', '09:00'), at('2026-11-10', '10:00'), { name: '디자인 1' });
  connection(store, 2, bob, 'pve-150', at('2026-11-10', '11:00'), null, { name: '개발 1', seen: at('2026-11-10', '11:30') });
  connection(store, 3, alice, 'pve-150', at('2026-11-10', '11:10'), null, { name: '개발 1', seen: at('2026-11-10', '11:20') });
  connection(store, 4, alice, 'pve-149', at('2026-11-09', '23:50'), at('2026-11-10', '00:10'));
  relay.sessions.set(uuid(2), { id: uuid(2), ws: {} });
  store.createSession(store.findUser('alice'), hash(1), at('2026-11-10', '08:55'), 400 * DAY, 'client', { issuer: 'legacy' });
  noteLogin(store, hash(1), { address: '2001:db8:1:2::/64' });
  store.db.prepare("INSERT INTO usage_logins(user_id,started_at,ended_at,end_reason,estimated,source) VALUES(?,?,?,?,1,'audit')").run(bob, at('2026-11-10', '10:55'), at('2026-11-10', '11:40'), 'logout');
  store.db.prepare("INSERT INTO usage_logins(user_id,started_at,source) VALUES(?,?,'audit')").run(bob, at('2026-11-10', '07:00'));
  const day = usageEvents(store, relay, { from: '2026-11-10', to: '2026-11-10' }, now);
  assert.deepEqual([day.timeZone, day.page, day.pageSize, day.more, day.counts, day.accounts], ['Asia/Seoul', 1, usagePageSize, false, { logins: 3, connections: 3 },
    [{ account: 'bob', logins: 2, connections: 1 }, { account: 'alice', logins: 1, connections: 2 }].sort((a, b) => a.account.localeCompare(b.account))]);
  const clockOf = value => value === null ? null : new Date(value).toLocaleTimeString('en-GB', { hour: '2-digit', minute: '2-digit', timeZone: 'Asia/Seoul' });
  assert.deepEqual(day.events.map(e => [e.kind, e.account, clockOf(e.startedAt), clockOf(e.endedAt), e.live, e.durationMs === null ? null : e.durationMs / MIN, e.estimated, e.endReason, e.desktopName ?? null]), [
    ['connection', 'alice', '11:10', '11:20', false, 10, true, 'unknown', '개발 1'],      // open in the table, gone from the relay: its last heartbeat
    ['connection', 'bob', '11:00', null, true, 60, false, null, '개발 1'],
    ['login', 'bob', '10:55', '11:40', false, 45, true, 'logout', null],
    ['connection', 'alice', '09:00', '10:00', false, 60, false, 'client_stopped', '디자인 1'],
    ['login', 'alice', '08:55', null, true, 185, false, null, null],
    ['login', 'bob', '07:00', null, false, null, false, null, null]]);                    // an old record without an end
  assert.deepEqual(day.events[4], { kind: 'login', account: 'alice', startedAt: new Date(at('2026-11-10', '08:55')).toISOString(), endedAt: null, live: true, durationMs: 185 * MIN, estimated: false, endReason: null, platform: 'android', version: null, address: '2001:db8:1:2::/64', source: 'server' });
  assert.deepEqual(Object.keys(day.events[1]).sort(), ['account', 'activeMs', 'address', 'desktopId', 'desktopName', 'durationMs', 'endReason', 'endedAt', 'estimated', 'kind', 'live', 'mode', 'platform', 'sessionId', 'source', 'startedAt', 'version'].filter(key => key !== 'sessionId'));
  assert.equal(JSON.stringify(day).includes(hash(1)), false, 'no token hash leaves the broker');
  const mine = usageEvents(store, relay, { from: '2026-11-09', to: '2026-11-10', account: 'alice' }, now);
  assert.deepEqual([mine.events.map(e => e.kind), mine.counts, mine.accounts.length], [['connection', 'connection', 'login', 'connection'], { logins: 1, connections: 3 }, 1]);
  const desk = usageEvents(store, relay, { from: '2026-11-09', to: '2026-11-10', desktopId: 'pve-149' }, now);
  assert.deepEqual([desk.events.map(e => [e.kind, e.account]), desk.counts], [[['connection', 'alice'], ['connection', 'alice']], { logins: 0, connections: 2 }]);
  assert.deepEqual(usageEvents(store, relay, { from: '2026-11-10', to: '2026-11-10', account: 'nobody' }, now).events, []);
  for (const page of [0, 1.5, 501, '2']) assert.equal(usageEvents(store, relay, { from: '2026-11-10', to: '2026-11-10', page }, now), null);
  assert.equal(usageEvents(store, relay, { from: '2026-11-11', to: '2026-11-10' }, now), null);
  // Everyone's events at once: a month at most. One account or one desktop may span the whole range.
  assert.equal(usageAllEventsDays, 31);
  assert.equal(usageEvents(store, relay, { from: '2026-10-10', to: '2026-11-10' }, now), null); assert.ok(usageEvents(store, relay, { from: '2026-10-11', to: '2026-11-10' }, now));
  assert.equal(usageEvents(store, relay, { from: '2025-11-10', to: '2026-11-10', account: 'alice' }, now).events.length, 4); assert.equal(usageEvents(store, relay, { from: '2025-11-10', to: '2026-11-10', desktopId: 'pve-149' }, now).events.length, 2);
  // Paging: newest first, each row once.
  for (let n = 0; n < usagePageSize + 30; n++) connection(store, 1000 + n, bob, 'pve-150', at('2026-11-05', '00:00') + n * MIN, at('2026-11-05', '00:00') + n * MIN + 30000);
  const one = usageEvents(store, relay, { from: '2026-11-05', to: '2026-11-05' }, now), two = usageEvents(store, relay, { from: '2026-11-05', to: '2026-11-05', page: 2 }, now);
  assert.deepEqual([one.events.length, one.more, two.events.length, two.more, one.counts.connections], [usagePageSize, true, 30, false, usagePageSize + 30]);
  assert.equal(new Set([...one.events, ...two.events].map(e => e.startedAt)).size, usagePageSize + 30); assert.ok(one.events[0].startedAt > one.events.at(-1).startedAt && one.events.at(-1).startedAt > two.events[0].startedAt);
  store.close();
});

test('live: who is signed in and who is connected now, today and the running totals', () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), now = Date.now();
  const usage = new UsageRecorder({ store, relay, now: () => now - 10 * MIN });
  store.createSession(store.findUser('alice'), hash(1), now - 3 * HOUR, DAY, 'client', { issuer: 'legacy' });
  store.createSession(store.findUser('bob'), hash(2), now - HOUR, DAY, 'client', { issuer: 'legacy' });
  store.createSession(store.findUser('bob'), hash(3), now - 2 * HOUR, DAY, 'client', { issuer: 'legacy' });
  store.createSession(store.findUser('admin'), hash(4), now, DAY, 'admin', { issuer: 'admin' });
  store.db.prepare("UPDATE sessions SET issuer='windows-pc-v1' WHERE token_hash=?").run(hash(1)); store.db.prepare("UPDATE usage_logins SET issuer='windows-pc-v1',platform='windows' WHERE token_hash=?").run(hash(1));
  noteLogin(store, hash(1), { address: '203.0.113.7' }); noteClientReport(store, hash(1), f.id('alice'), { version: '1.0.41', events: [] });
  store.db.prepare('INSERT INTO session_activity(token_hash,tracking_started_at,last_input_at) VALUES(?,?,?)').run(hash(1), now - 3 * HOUR, now - 2 * MIN);   // used by the idle sign-out only
  const attached = relaySession(f, 1, 'alice', 'pve-149'), ticket = relaySession(f, 2, 'bob', 'pve-150', { ws: null, streamReady: false });
  relay.sessions.set(attached.id, attached); relay.sessions.set(ticket.id, ticket); usage.attached(attached);
  store.logout(hash(3));
  const live = usageLive(store, relay, now);
  // "Today" is the local day of `now`: just after midnight the sign-ins 1–3 hours ago are yesterday's.
  const todayFrom = dayStart(dayKey(now)), todays = starts => starts.filter(at => at >= todayFrom).length;
  assert.deepEqual([live.protocol, live.timeZone, live.people, live.today, live.totals, live.retentionDays], ['usage-v1', 'Asia/Seoul', 2,
    { date: dayKey(now), logins: todays([now - 3 * HOUR, now - HOUR, now - 2 * HOUR]), connections: todays([now - 10 * MIN]) }, { logins: 3, connections: 1 }, usageRetentionDays]);
  assert.ok(Number.isFinite(Date.parse(live.recordingSince)));
  assert.deepEqual(live.logins, [
    { account: 'bob', since: new Date(now - HOUR).toISOString(), platform: 'android', version: null, address: null, connections: 0, desktops: [] },
    { account: 'alice', since: new Date(now - 3 * HOUR).toISOString(), platform: 'windows', version: '1.0.41', address: '203.0.113.7', connections: 1, desktops: ['디자인 1'] }], 'who, with what, from where, since when; nothing about their input');
  assert.doesNotMatch(JSON.stringify(live), /input/i);
  assert.deepEqual(live.connections, [{ sessionId: uuid(1), account: 'alice', desktopId: 'pve-149', desktopName: '디자인 1', mode: 'stream', since: new Date(now - 10 * MIN).toISOString(), ready: true, platform: 'windows', version: '1.0.41', address: '203.0.113.7', activeMs: null, screens: [], fps: null, kbps: null }], 'a ticket no client attached to is not a connection');
  for (const secret of [hash(1), hash(2)]) assert.equal(JSON.stringify(live).includes(secret), false);
  store.close();
});

test('usage history is kept for two years and at most two million rows; what still runs stays', () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), now = Date.now(), old = now - usageRetentionMs - DAY;
  assert.equal(usageRetentionDays, 730); assert.equal(usageRetentionMs, 730 * DAY); assert.equal(usageRowsKept, 2000000);
  connection(store, 1, alice, 'pve-149', old, old + HOUR); connection(store, 2, alice, 'pve-149', old, null); connection(store, 3, alice, 'pve-149', now - 729 * DAY, now - 729 * DAY + HOUR);
  const login = (start, token = null) => store.db.prepare('INSERT INTO usage_logins(user_id,token_hash,started_at,ended_at) VALUES(?,?,?,?)').run(alice, token, start, token ? null : start + HOUR);
  login(old); login(old, hash(1)); login(now - 729 * DAY);
  while (pruneStep(store, now));
  assert.deepEqual(store.db.prepare('SELECT session_id FROM usage_connections ORDER BY id').all().map(row => row.session_id), [uuid(2), uuid(3)]);
  assert.deepEqual(store.db.prepare('SELECT started_at,token_hash FROM usage_logins ORDER BY id').all().map(row => [row.started_at, row.token_hash]), [[old, hash(1)], [now - 729 * DAY, null]]);
  // The row cap: ids beyond the newest two million go, oldest first.
  store.db.prepare("INSERT INTO usage_connections(id,session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at) VALUES(?,?,?,'pve-149','x','stream',?,?,?)").run(usageRowsKept + 3, uuid(9), alice, now, now, now);
  store.db.prepare('INSERT INTO usage_logins(id,user_id,started_at,ended_at) VALUES(?,?,?,?)').run(usageRowsKept + 3, alice, now, now);
  while (pruneStep(store, now));
  assert.deepEqual(store.db.prepare('SELECT session_id FROM usage_connections ORDER BY id').all().map(row => row.session_id), [uuid(2), uuid(9)], 'the running connection stays');
  assert.deepEqual(store.db.prepare('SELECT id FROM usage_logins ORDER BY id').all().map(row => row.id), [2, usageRowsKept + 3], 'the live sign-in stays');
  store.close();
});

// The real relay and HTTP surface: one Host, one client, one administrator.
async function broker(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), origin = 'https://usage.invalid', tokens = {};
  for (const [name, role, purpose] of [['admin', 'admin', 'admin'], ['alice', 'user', 'client']]) {
    store.addUser({ name, passwordHash: 'fixture', role });
    tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, purpose, purpose === 'admin' ? { issuer: 'admin' } : {});
  }
  const vms = [{ vmid: 149, node: 'fixture', name: 'TESTER', status: 'running' }];
  store.syncProxmox(vms, 'fixture'); store.assign('alice', 'pve-149');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  const code = newToken(), machine = '00000000-1234-1234-1234-000000000149', hostToken = newToken();
  store.issueEnrollment('pve-149', machine, tokenHash(code), 'fixture');
  store.consumeEnrollment(tokenHash(code), machine, { hostname: 'fixture', version: '1.0.45', tokenHash: tokenHash(hostToken) });
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox: { inventory: async () => vms }, relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); try { store.close(); } catch { /* closed by the test */ } });
  const base = `http://127.0.0.1:${server.address().port}`;
  const admin = async (method, path, { cookie = tokens.admin, write = method !== 'GET' } = {}) => {
    const response = await fetch(base + '/api/v1/admin' + path, { method, headers: { ...(cookie ? { Cookie: '__Secure-multitap-admin=' + cookie } : {}), ...(write ? { Origin: origin, 'X-CSRF-Token': vault.csrf(cookie), 'Content-Type': 'application/json' } : {}) }, body: write ? '{}' : undefined });
    return { status: response.status, text: await response.text(), get body() { return JSON.parse(this.text); } };
  };
  const client = async (method, path, body) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens.alice, ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    return { status: response.status, body: await response.json() };
  };
  const host = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostToken, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
  await once(host, 'open'); t.after(() => host.close());
  const replies = []; host.on('message', data => replies.push(JSON.parse(data.toString())));
  const reply = async type => { for (let i = 0; i < 300; i++) { const index = replies.findIndex(value => value.type === type); if (index >= 0) return replies.splice(index, 1)[0]; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('No ' + type); };
  host.send(JSON.stringify({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] } }));
  await reply('host.capabilities.ack');
  return { store, server, base, tokens, hostToken, admin, client, reply };
}
const until = async (check, what) => { for (let i = 0; i < 300; i++) { const value = await check(); if (value) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out: ' + what); };

test('the usage reads are for administrators only, read-only, bounded and take no query', async t => {
  const f = await broker(t), today = dayKey(Date.now());
  for (const path of ['/usage/live', `/usage/summary/${today}/${today}`, `/usage/events/${today}/${today}`, `/usage/events/${today}/${today}/user/alice`, `/usage/events/${today}/${today}/desktop/pve-149/page/2`, `/usage/events/${today}/${today}/page/1`]) {
    assert.equal((await f.admin('GET', path, { cookie: null })).status, 401, path);
    assert.equal((await fetch(f.base + '/api/v1/admin' + path, { headers: { Authorization: 'Bearer ' + f.tokens.alice } })).status, 401, 'a client token is not an administrator session');
    assert.equal((await f.admin('GET', path, { cookie: f.tokens.alice })).status, 401);
    assert.equal((await f.admin('POST', path)).status, 405, path);
    const ok = await f.admin('GET', path);
    assert.equal(ok.status, 200, path); assert.equal(ok.body.protocol, 'usage-v1');
    for (const secret of [f.tokens.admin, f.tokens.alice, tokenHash(f.tokens.alice), f.hostToken]) assert.equal(ok.text.includes(secret), false, path);
  }
  for (const path of ['/usage', '/usage/', '/usage/live/x', '/usage/summary/' + today, `/usage/events/${today}/${today}/user`, `/usage/events/${today}/${today}/page/0`, `/usage/events/${today}/${today}/page/12345`, `/usage/events/${today}/${today}/other/x`]) assert.equal((await f.admin('GET', path)).status, 404, path);
  for (const path of [`/usage/summary/${today}/2020-01-01`, '/usage/summary/2026-02-30/2026-03-01', '/usage/summary/2024-01-01/2026-01-01', `/usage/events/${today}/${today}/user/%E0%A4%A`, `/usage/events/${today}/${today}/page/501`, `/usage/events/2026-01-01/2026-03-01`]) {
    const refused = await f.admin('GET', path); assert.deepEqual([refused.status, refused.body.error.code], [400, 'invalid_usage_range'], path);
  }
  assert.equal((await f.admin('GET', '/usage/live?x=1')).status, 400);
  // The page's own files are on the server's short list of static files.
  for (const file of ['/admin/js/usage.js', '/admin/usage.css']) assert.equal((await fetch(f.base + file)).status, 200, file);
  const mine = (await f.admin('GET', `/usage/events/${today}/${today}/user/${encodeURIComponent('alice')}`)).body;
  assert.deepEqual([mine.counts, mine.events.map(e => [e.kind, e.account, e.live])], [{ logins: 1, connections: 0 }, [['login', 'alice', true]]]);
});

test('a relayed connection is recorded with its address and the client version it reports, and ends with the broker', async t => {
  const f = await broker(t);
  const connect = await f.client('POST', '/desktops/pve-149/connect', {});
  assert.equal(connect.status, 200);
  assert.deepEqual((await f.admin('GET', '/usage/live')).body.connections, [], 'a ticket is not a connection');
  const ws = new WebSocket(f.base.replace('http:', 'ws:') + '/api/v1/sessions/' + connect.body.sessionId, { headers: { Authorization: 'Bearer ' + f.tokens.alice }, perMessageDeflate: false });
  await once(ws, 'open'); await f.reply('session.start');
  const live = await until(async () => { const value = (await f.admin('GET', '/usage/live')).body; return value.connections.length ? value : null; }, 'live connection');
  assert.deepEqual(live.connections.map(c => [c.sessionId, c.account, c.desktopId, c.desktopName, c.mode, c.address, c.version, c.ready]), [[connect.body.sessionId, 'alice', 'pve-149', 'TESTER', 'stream', '127.0.0.1', null, false]]);
  assert.ok(Math.abs(Date.now() - Date.parse(live.connections[0].since)) < 5000);
  assert.deepEqual([live.people, live.logins.map(login => [login.account, login.connections]), live.today.connections, live.totals.connections], [1, [['alice', 1]], 1, 1]);
  const report = await f.client('POST', '/client/diagnostics', { protocol: 'client-diagnostics-v1', runId: 'd'.repeat(32), sequence: 1, version: '1.0.42', events: [{ time: new Date().toISOString(), event: 'streamReady', mode: 'stream', desktopId: 'pve-149', sessionId: connect.body.sessionId, values: { ok: true } }] });
  assert.equal(report.status, 202);
  const versions = (await f.admin('GET', '/usage/live')).body;
  assert.deepEqual([versions.connections[0].version, versions.logins[0].version], ['1.0.42', '1.0.42']);
  // The client says goodbye: an exact end.
  ws.close(); await once(ws, 'close');
  const today = dayKey(Date.now());
  const ended = await until(async () => { const value = (await f.admin('GET', `/usage/events/${today}/${today}/desktop/pve-149`)).body; return value.events[0]?.live === false ? value : null; }, 'ended connection');
  assert.deepEqual(ended.events.map(e => [e.kind, e.account, e.estimated, e.endReason, e.address, e.version, e.source]), [['connection', 'alice', false, 'client_disconnected', '127.0.0.1', '1.0.42', 'server']]);
  assert.ok(ended.events[0].durationMs >= 0 && ended.events[0].durationMs < 5000);
  assert.deepEqual((await f.admin('GET', '/usage/live')).body.connections, []);
  // A second connection is still running when the broker stops: it ends there, exactly.
  const again = await f.client('POST', '/desktops/pve-149/connect', {});
  assert.equal(again.status, 200, JSON.stringify(again.body));
  const second = new WebSocket(f.base.replace('http:', 'ws:') + '/api/v1/sessions/' + again.body.sessionId, { headers: { Authorization: 'Bearer ' + f.tokens.alice }, perMessageDeflate: false });
  second.on('error', () => {}); await once(second, 'open');
  await until(async () => (await f.admin('GET', '/usage/live')).body.connections.length === 1, 'second connection');
  // The sign-out is recorded with its reason.
  assert.equal((await f.client('POST', '/auth/logout', {})).status, 200);
  await new Promise(resolve => f.server.close(resolve));
  const rows = f.store.db.prepare('SELECT session_id,ended_at IS NOT NULL ended,end_reason,estimated FROM usage_connections ORDER BY id').all().map(row => ({ ...row }));
  assert.deepEqual(rows.map(row => [row.session_id, row.ended, row.estimated]), [[connect.body.sessionId, 1, 0], [again.body.sessionId, 1, 0]]);
  assert.ok(['authorization_revoked', 'server_stopping', 'client_disconnected'].includes(rows[1].end_reason), rows[1].end_reason);
  assert.deepEqual(f.store.db.prepare('SELECT end_reason,token_hash FROM usage_logins').all().map(row => ({ ...row })), [{ end_reason: 'logout', token_hash: null }]);
  f.store.close();
});

// An earlier broker made usage_login_ended with CAST(...) alone, which can record a
// sign-out one millisecond early; the next start replaces that trigger with the rounding one.
test('the sign-out trigger of an earlier broker is replaced by the rounding one on start', () => {
  const { store } = fixture();
  const sql = () => store.db.prepare("SELECT sql FROM sqlite_master WHERE type='trigger' AND name='usage_login_ended'").get().sql;
  assert.match(sql(), /round\(unixepoch\('subsec'\)\*1000\)/);
  const old = sql().replaceAll("CAST(round(unixepoch('subsec')*1000) AS INTEGER)", "CAST(unixepoch('subsec')*1000 AS INTEGER)");
  store.db.exec('DROP TRIGGER usage_login_ended'); store.db.exec(old);
  assert.doesNotMatch(sql(), /round\(/);
  installUsage(store);
  assert.match(sql(), /round\(unixepoch\('subsec'\)\*1000\)/);
  installUsage(store);
  assert.equal(store.db.prepare("SELECT count(*) AS n FROM sqlite_master WHERE type='trigger' AND name LIKE 'usage_login_%'").get().n, 3);
});
// Records are kept by desktop id (a VM's number) for two years. A VM whose Host was deleted and added again (or a
// new VM under a number used before) starts its 데스크톱별 count at the new registration; a desktop with no Host is
// not listed. 사용자별 and the totals keep every connection.
test('summary: 데스크톱별 counts a desktop from its current Host registration; a desktop without a Host is not listed', async () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay();
  connection(store, 1, alice, 'pve-149', at('2026-11-08', '09:00'), at('2026-11-08', '10:00'), { name: '옛 VM' });
  connection(store, 2, bob, 'pve-149', at('2026-11-09', '11:00'), at('2026-11-09', '11:30'), { name: '새 VM' });
  connection(store, 3, bob, 'pve-150', at('2026-11-09', '12:00'), at('2026-11-09', '12:15'));
  f.host('pve-149', at('2026-11-09', '10:00'));
  store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run('pve-150');
  const summary = await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-10' }, at('2026-11-10', '09:00'));
  assert.deepEqual(summary.desktops.map(d => [d.desktopId, d.desktopName, d.connections, d.connectedMs / MIN]), [['pve-149', '새 VM', 1, 30]]);
  assert.deepEqual([summary.totals.connections, summary.totals.connectedMs / MIN], [3, 105], 'every connection still counts in the totals');
  assert.deepEqual(summary.users.map(u => [u.account, u.connectedMs / MIN]), [['alice', 60], ['bob', 45]]);
});

// app-monitoring-v1 (http.mjs): 모니터링 inside the apps. An app's sign-in of an administrator reads what the
// console reads; a person's sign-in, an administrator page's cookie used as a token and no token at all read nothing.
test('an administrator signed in to an app reads the same three; anyone else is refused', async t => {
  const f = await broker(t), today = dayKey(Date.now());
  const signIn = name => { const token = newToken(); f.store.createSession(f.store.findUser(name), tokenHash(token), Date.now(), 3600000, 'client', {}); return token; };
  f.store.addUser({ name: 'manager', passwordHash: 'fixture', role: 'admin' });
  const app = signIn('admin'), manager = signIn('manager');
  const get = async (path, token, method = 'GET') => {
    const response = await fetch(f.base + '/api/v1' + path, { method, headers: token ? { Authorization: 'Bearer ' + token } : {} });
    return { status: response.status, text: await response.text(), get body() { return JSON.parse(this.text); } };
  };
  const paths = ['/usage/live', `/usage/summary/${today}/${today}`, `/usage/events/${today}/${today}`, `/usage/events/${today}/${today}/user/alice`, `/usage/events/${today}/${today}/desktop/pve-149/page/2`, `/usage/events/${today}/${today}/page/1`];
  for (const path of paths) {
    assert.equal((await get(path, null)).status, 401, path);
    assert.equal((await get(path, f.tokens.admin)).status, 401, 'an administrator page is not an app');
    const person = await get(path, f.tokens.alice);
    assert.deepEqual([person.status, person.body.error.code], [403, 'administrator_required'], path);
    assert.equal((await get(path, app, 'POST')).status, 405, path);
    const ok = await get(path, app), page = await f.admin('GET', path);
    assert.equal(ok.status, 200, path); assert.equal(ok.body.protocol, 'usage-v1');
    const plain = ({ checkedAt, ...value }) => value;
    // The same answer the console gets; only a running sign-in's or connection's length moves between two reads.
    if (path !== '/usage/live') assert.deepEqual(Object.keys(plain(ok.body)).sort(), Object.keys(plain(page.body)).sort(), path);
    else assert.deepEqual([ok.body.people, ok.body.logins.map(login => login.account).sort(), ok.body.connections], [page.body.people, page.body.logins.map(login => login.account).sort(), page.body.connections]);
    for (const secret of [f.tokens.admin, f.tokens.alice, app, manager, tokenHash(app), f.hostToken]) assert.equal(ok.text.includes(secret), false, path);
  }
  // Who is signed in now: the three apps (two administrators' and a person's), not the administrator page.
  const live = (await get('/usage/live', app)).body;
  assert.deepEqual([live.people, live.logins.map(login => login.account).sort()], [3, ['admin', 'alice', 'manager']]);
  // A person learns nothing from the path either: every path under it answers the same refusal.
  for (const path of ['/usage/', '/usage/live/x', '/usage/nothing', `/usage/summary/${today}/2020-01-01`]) assert.equal((await get(path, f.tokens.alice)).status, 403, path);
  for (const path of ['/usage/', '/usage/live/x', '/usage/summary/' + today, `/usage/events/${today}/${today}/user`, `/usage/events/${today}/${today}/page/0`, `/usage/events/${today}/${today}/other/x`]) assert.equal((await get(path, app)).status, 404, path);
  assert.equal((await get('/usage', app)).status, 404);
  for (const path of [`/usage/summary/${today}/2020-01-01`, '/usage/summary/2026-02-30/2026-03-01', '/usage/summary/2024-01-01/2026-01-01', `/usage/events/${today}/${today}/user/%E0%A4%A`, `/usage/events/${today}/${today}/page/501`, '/usage/events/2026-01-01/2026-03-01']) {
    const refused = await get(path, app); assert.deepEqual([refused.status, refused.body.error.code], [400, 'invalid_usage_range'], path);
  }
  assert.equal((await get('/usage/live?x=1', app)).status, 400);
  // The list of desktops tells an administrator's app that the reads are there, and nobody else.
  assert.deepEqual((await get('/desktops', app)).body.features, { desktopOrganize: 1, monitoring: 2 });
  assert.deepEqual((await get('/desktops', f.tokens.alice)).body.features, { desktopOrganize: 1 });
  // No longer an administrator: the sign-in is gone with the role, and a new one of that account is a person's.
  assert.equal((await get('/usage/live', manager)).status, 200);
  f.store.updateUser('manager', { role: 'user' }, 'fixture');
  assert.equal((await get('/usage/live', manager)).status, 401);
  assert.equal((await get('/usage/live', signIn('manager'))).status, 403);
  // A window that asks every few seconds stays far below the limit; a flood is turned away and says so.
  let refused = null;
  for (let i = 0; i < 260 && !refused; i++) { const answer = await get('/usage/live', app); if (answer.status !== 200) refused = answer; }
  assert.deepEqual([refused?.status, refused?.body.error.code], [429, 'too_many_usage_requests']);
});

// ---- Monitoring level 2 (usageAppLevel): the picture's figures in 지금, the hours of the week, the most at once and
// the platforms in the summary, and the day's timeline. Days are the server's own, so every time below is built from
// dayStart(), the clock the code itself reads.
const local = (day, time = '00:00') => { const [hours, minutes] = time.split(':').map(Number); return dayStart(day) + hours * HOUR + minutes * MIN; };
const isoOf = ms => new Date(ms).toISOString();
const total = list => list.reduce((sum, value) => sum + value, 0);
// 168 numbers from { the hour's place in the week: minutes }. Monday 00:00 is 0, Sunday 23:00 is 167.
const weekOf = minutes => { const list = new Array(168).fill(0); for (const [index, value] of Object.entries(minutes)) list[index] = value * MIN; return list; };
const MON = 0, TUE = 24, SAT = 5 * 24, SUN = 6 * 24;
const platformOf = (store, n, platform) => store.db.prepare('UPDATE usage_connections SET platform=? WHERE session_id=?').run(platform, uuid(n));
// What a platform has, without those that have nothing (whether an empty one is listed is not what these tests are about).
const shares = summary => Object.fromEntries(Object.entries(summary.platforms).filter(([, value]) => value.connections || value.connectedMs).map(([name, value]) => [name, [value.connections, value.connectedMs / MIN]]));
const signIn = (store, userId, start, end, { token = null, reason = end === null ? null : 'logout', estimated = 0, platform = null, source = 'server' } = {}) =>
  store.db.prepare('INSERT INTO usage_logins(user_id,token_hash,started_at,ended_at,end_reason,estimated,platform,source) VALUES(?,?,?,?,?,?,?,?)').run(userId, token, start, end, reason, estimated, platform, source);

test('live: every connection says its screens and, while its Host keeps saying it, its rate', () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), now = Date.now();
  const add = (n, account, desktopId, extra = {}) => { const session = relaySession(f, n, account, desktopId, extra); relay.sessions.set(session.id, session); return session; };
  const figures = (at = now) => Object.fromEntries(usageLive(store, relay, at).connections.map(c => [c.sessionId, { screens: c.screens, fps: c.fps, kbps: c.kbps }]));
  const fresh = add(1, 'alice', 'pve-149'), edge = add(2, 'bob', 'pve-150'), old = add(3, 'alice', 'pve-150'), ahead = add(4, 'bob', 'pve-149');
  const away = add(5, 'alice', 'pve-149', { ws: null, detached: { reason: 'client_timeout', at: now - 2000, until: now + 13000 } });
  const track = (id, width, height, left) => ({ id, epoch: 1, width, height, sourceWidth: width, sourceHeight: height, left, top: 0, primary: id === '0', bitrateTarget: 4000000 });
  const two = add(6, 'bob', 'pve-150', { trackState: { info: { type: 'stream.tracks.info', topologyEpoch: 1, tracks: [track('0', 2560, 1440, 0), track('1', 1920, 1080, 2560)] } } });
  add(7, 'alice', 'pve-150'); add(8, 'bob', 'pve-149', { trackState: { info: null } });
  const info = { type: 'stream.info', codec: 'h264', width: 1920, height: 1080, sourceWidth: 2560, sourceHeight: 1440, fpsTarget: 60 }, full = [{ width: 1920, height: 1080 }];
  for (const session of [fresh, edge, old, ahead, away]) noteStreamPicture(session, info);
  noteStreamPicture(two, { width: 800, height: 600 });      // one picture's size, said earlier: with two screens the track state counts
  noteStreamStats(fresh, 59.94, 8200.4, now - 1000); noteStreamStats(edge, 30, 4000, now - usageStatsFreshMs); noteStreamStats(old, 30, 4000, now - usageStatsFreshMs - 1);
  noteStreamStats(ahead, 30, 4000, now + 1); noteStreamStats(away, 30, 4000, now - 1000); noteStreamStats(two, 120, 30000, now);
  assert.equal(usageStatsFreshMs, 15000);
  let seen = figures();
  assert.deepEqual(Object.keys(seen).sort(), [1, 2, 3, 4, 5, 6, 7, 8].map(uuid));
  assert.deepEqual(seen[uuid(1)].screens, full, 'the width and height of the picture, nothing else of what the Host said');
  assert.ok(Math.abs(seen[uuid(1)].fps - 59.94) <= 0.05 && Math.abs(seen[uuid(1)].kbps - 8200.4) <= 0.5, JSON.stringify(seen[uuid(1)]));
  assert.deepEqual(seen[uuid(2)], { screens: full, fps: 30, kbps: 4000 }, 'said 15 s ago: still its rate');
  assert.deepEqual(seen[uuid(3)], { screens: full, fps: null, kbps: null }, 'a Host silent for longer has no rate; the size stays');
  assert.deepEqual(seen[uuid(4)], { screens: full, fps: null, kbps: null }, 'said at a moment that has not come');
  assert.deepEqual(seen[uuid(5)], { screens: full, fps: null, kbps: null }, 'the client is away: no rate now');
  assert.deepEqual(seen[uuid(6)], { screens: [{ width: 2560, height: 1440 }, { width: 1920, height: 1080 }], fps: 120, kbps: 30000 }, 'two screens, from the track state');
  assert.deepEqual([seen[uuid(7)], seen[uuid(8)]], [{ screens: [], fps: null, kbps: null }, { screens: [], fps: null, kbps: null }], 'nothing said yet');
  // The client that was away comes back while its Host's last word is still fresh; then time passes without a word.
  away.ws = {}; away.detached = null;
  assert.deepEqual(figures()[uuid(5)], { screens: full, fps: 30, kbps: 4000 });
  seen = figures(now + usageStatsFreshMs);
  assert.deepEqual([seen[uuid(1)].fps, seen[uuid(1)].kbps, seen[uuid(6)].fps, seen[uuid(6)].kbps, seen[uuid(4)].fps], [null, null, 120, 30000, 30]);
  // A new size replaces the one before; what is not a size or not a rate changes nothing and breaks nothing.
  noteStreamPicture(fresh, { ...info, width: 1280, height: 720 });
  for (const bad of [{ width: 0, height: 720 }, { width: 1280.5, height: 720 }, { width: '1280', height: '720' }, { width: 16385, height: 720 }, { width: -1280, height: 720 }, { width: 1280 }, {}, null, undefined, 'x']) noteStreamPicture(fresh, bad);
  noteStreamStats(fresh, 0, 0, now);       // a still screen: nothing encoded is a rate too, not an unknown one
  for (const [fps, kbps] of [[NaN, 100], [60, Infinity], [-1, 100], [60, -1], ['60', 100], [60, null], [undefined, undefined]]) noteStreamStats(fresh, fps, kbps, now);
  assert.doesNotThrow(() => { for (const none of [null, undefined]) { noteStreamPicture(none, info); noteStreamStats(none, 60, 100, now); } });
  assert.deepEqual(figures()[uuid(1)], { screens: [{ width: 1280, height: 720 }], fps: 0, kbps: 0 });
  // Both are known to the hand-over to the next server (session-carry.mjs): a stream that has them can still go on.
  assert.deepEqual(unknownFields({ usagePicture: fresh.usagePicture, usageStats: fresh.usageStats }), []);
  assert.deepEqual(Object.keys(usageLive(store, relay, now).connections[0]).sort(), ['account', 'activeMs', 'address', 'desktopId', 'desktopName', 'fps', 'kbps', 'mode', 'platform', 'ready', 'screens', 'sessionId', 'since', 'version']);
  store.close();
});

test('summary: the hours of the week, the most at once and each platform\'s share', async () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay();
  assert.equal(new Date(local('2026-11-09', '12:00')).getDay(), 1, '2026-11-09 is a Monday: 11-08 is the last day of a week, 11-10 the second of the next');
  for (const [n, user, desktopId, start, end, platform] of [
    [1, alice, 'pve-149', local('2026-11-08', '23:30'), local('2026-11-09', '01:15'), 'windows'],     // over midnight, Sunday into Monday
    [2, bob, 'pve-150', local('2026-11-09', '00:45'), local('2026-11-09', '02:00'), 'android'],       // beside 1 for half an hour
    [3, alice, 'pve-150', local('2026-11-09', '02:00'), local('2026-11-09', '03:00'), 'web'],         // begins at the moment 2 ends
    [4, bob, 'pve-150', local('2026-11-10', '08:00'), null, null],                                    // running, and no platform was recorded
    [5, bob, 'pve-150', local('2026-11-07', '22:00'), local('2026-11-08', '00:30'), 'windows'],       // began before the range
    [6, alice, 'pve-149', local('2026-11-10', '08:30'), local('2026-11-10', '08:50'), 'linux'],       // a platform nobody knows
    [7, alice, 'pve-151', local('2026-11-10', '08:40'), local('2026-11-10', '08:45'), 'android'],
  ]) { connection(store, n, user, desktopId, start, end, end === null ? { seen: local('2026-11-10', '08:59') } : {}); platformOf(store, n, platform); }
  relay.sessions.set(uuid(4), { id: uuid(4), ws: {} });
  const now = local('2026-11-10', '09:00'), summary = await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-10' }, now);
  assert.equal(summary.weekHours.length, 168);
  assert.deepEqual(summary.weekHours, weekOf({ [SUN]: 30, [SUN + 23]: 30, [MON]: 75, [MON + 1]: 75, [MON + 2]: 60, [TUE + 8]: 85 }));
  assert.deepEqual([summary.totals.connectedMs / MIN, total(summary.weekHours) / MIN, summary.totals.connections], [355, 355, 6], 'the hours add up to the connected time');
  assert.deepEqual(summary.peak, { count: 3, at: isoOf(local('2026-11-10', '08:40')) });
  assert.deepEqual(summary.dailyPeak, [1, 2, 3], 'Sunday: one as it began and another as it ended, never together');
  assert.deepEqual(shares(summary), { windows: [1, 135], android: [2, 80], web: [1, 60], unknown: [2, 80] }, 'connections that began in the range, and the time inside it');
  assert.deepEqual([total(Object.values(summary.platforms).map(value => value.connections)), total(Object.values(summary.platforms).map(value => value.connectedMs))], [summary.totals.connections, summary.totals.connectedMs]);
  for (const name of Object.keys(summary.platforms)) assert.ok(['windows', 'android', 'web', 'unknown'].includes(name), name);
  // One day of it: what came over midnight is there from the day's first moment, and did not begin on it.
  const monday = await usageSummary(store, relay, { from: '2026-11-09', to: '2026-11-09' }, now);
  assert.deepEqual([monday.weekHours, monday.totals.connectedMs / MIN, monday.peak, monday.dailyPeak, shares(monday)],
    [weekOf({ [MON]: 75, [MON + 1]: 75, [MON + 2]: 60 }), 210, { count: 2, at: isoOf(local('2026-11-09', '00:45')) }, [2], { windows: [0, 75], android: [1, 75], web: [1, 60] }]);
  // A year: the same hour of the week from every week, one number a day.
  const year = await usageSummary(store, relay, { from: '2025-11-11', to: '2026-11-10' }, now);
  assert.deepEqual([year.weekHours, year.dailyPeak.length, year.dailyPeak.slice(-4), year.peak.count, total(year.weekHours)],
    [weekOf({ [SAT + 22]: 60, [SAT + 23]: 60, [SUN]: 30, [SUN + 23]: 30, [MON]: 75, [MON + 1]: 75, [MON + 2]: 60, [TUE + 8]: 85 }), 365, [1, 1, 2, 3], 3, year.totals.connectedMs]);
  // Nothing in the range: 168 zeros, nobody at once, a zero for every day.
  const empty = await usageSummary(store, relay, { from: '2026-10-01', to: '2026-10-07' }, now);
  assert.deepEqual([empty.weekHours, empty.peak, empty.dailyPeak, shares(empty)], [new Array(168).fill(0), { count: 0, at: null }, [0, 0, 0, 0, 0, 0, 0], {}]);
  // Read two rows at a time: the same answer.
  assert.deepEqual(await usageSummary(store, relay, { from: '2026-11-08', to: '2026-11-10' }, now, { chunk: 2, pause: async () => {} }), summary);
  store.close();
});

test('summary: a connection over midnight counts on both days, and one that ends as another begins was never beside it', async () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay(), now = local('2026-11-10', '09:00');
  connection(store, 1, alice, 'pve-149', local('2026-11-08', '22:00'), local('2026-11-09', '00:10'));
  connection(store, 2, bob, 'pve-150', local('2026-11-08', '23:00'), local('2026-11-09', '00:20'));
  connection(store, 3, alice, 'pve-150', local('2026-11-08', '21:00'), local('2026-11-09'));                           // ends at midnight exactly
  connection(store, 4, bob, 'pve-149', local('2026-11-09', '00:20'), local('2026-11-09', '00:40'));                     // begins as 2 ends
  connection(store, 5, alice, 'pve-149', local('2026-11-09', '05:00'), null, { seen: local('2026-11-09', '05:30') });   // open, gone from the relay: its last heartbeat ends it
  connection(store, 6, bob, 'pve-150', local('2026-11-02'), local('2026-11-02', '00:30'));                              // the Monday before
  const read = async (from, to) => {
    const summary = await usageSummary(store, relay, { from, to }, now);
    assert.equal(total(summary.weekHours), summary.totals.connectedMs, `${from}..${to}: the hours add up to the connected time`);
    assert.equal(Math.max(...summary.dailyPeak), summary.peak.count, `${from}..${to}: the range's most is its busiest day's`);
    return [summary.weekHours, summary.totals.connectedMs / MIN, summary.peak, summary.dailyPeak];
  };
  const sunday = { [SUN + 21]: 60, [SUN + 22]: 120, [SUN + 23]: 180 }, three = { count: 3, at: isoOf(local('2026-11-08', '23:00')) };
  assert.deepEqual(await read('2026-11-08', '2026-11-09'), [weekOf({ ...sunday, [MON]: 50, [MON + 5]: 30 }), 440, three, [3, 2]], 'two of the three were still there as Monday began');
  assert.deepEqual(await read('2026-11-09', '2026-11-09'), [weekOf({ [MON]: 50, [MON + 5]: 30 }), 80, { count: 2, at: isoOf(local('2026-11-09')) }, [2]], 'the one that ended at midnight is not on Monday');
  assert.deepEqual(await read('2026-11-08', '2026-11-08'), [weekOf(sunday), 360, three, [3]]);
  assert.deepEqual(await read('2026-11-02', '2026-11-09'), [weekOf({ ...sunday, [MON]: 80, [MON + 5]: 30 }), 470, three, [1, 0, 0, 0, 0, 0, 3, 2]], 'two Mondays in one hour of the week');
  store.close();
});

test('summary: a platform has its connections and its connected time, and nothing else', async () => {
  const f = fixture(), { store } = f, relay = fakeRelay();
  connection(store, 1, f.id('alice'), 'pve-149', local('2026-11-09', '09:00'), local('2026-11-09', '10:00')); platformOf(store, 1, 'windows');
  const summary = await usageSummary(store, relay, { from: '2026-11-09', to: '2026-11-10' }, local('2026-11-10', '09:00'));
  assert.deepEqual(summary.platforms.windows, { connections: 1, connectedMs: HOUR });
  store.close();
});

test('timeline: every connection and sign-in that touches the day, whenever it began', () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), bob = f.id('bob'), relay = fakeRelay();
  const day = '2026-11-10', before = '2026-11-09', after = '2026-11-11', now = local(after, '09:00'), beat = now - 10000, long = dayStart(day, -40), month = dayStart(day, -32) + 9 * HOUR;
  connection(store, 1, alice, 'pve-149', local(before, '23:00'), local(day, '00:30'), { name: '디자인 1' }); platformOf(store, 1, 'windows');   // began the day before
  connection(store, 2, bob, 'pve-150', local(day, '10:00'), null, { name: '개발 1', seen: beat }); platformOf(store, 2, 'android');             // began on the day, still running
  connection(store, 3, alice, 'pve-150', local(before, '22:00'), local(day));                                   // ended as the day began
  connection(store, 4, alice, 'pve-150', local(day, '11:00'), null, { seen: local(day, '11:20') });              // open, and the relay no longer has it
  connection(store, 5, bob, 'pve-149', local(before, '20:00'), null, { seen: local(before, '21:00') });          // the same, last heard of the day before
  connection(store, 6, bob, 'pve-149', local(after), local(after, '01:00'));                                     // began as the day ended
  connection(store, 7, bob, 'pve-150', long + 9 * HOUR, null, { seen: beat });                                   // running for 40 days (its client is away just now)
  connection(store, 8, alice, 'pve-149', long + 10 * HOUR, null, { seen: local(day, '05:00') });                 // open for 40 days, gone from the relay on the day
  connection(store, 9, alice, 'pve-149', long + 11 * HOUR, null, { seen: long + DAY });                          // the same, gone long before
  connection(store, 10, bob, 'pve-149', month, local(day, '01:00'));                                             // closed, began more than 31 days before the day: not looked for
  connection(store, 11, alice, 'pve-149', local(day, '23:30'), local(after, '00:30'));                           // ends the day after
  connection(store, 12, bob, 'pve-149', local(day, '06:00'), local(day, '06:30'), { estimated: 1 });
  store.db.prepare("UPDATE usage_connections SET end_reason='client_timeout' WHERE session_id=?").run(uuid(12));
  relay.sessions.set(uuid(2), { id: uuid(2), ws: {} }); relay.sessions.set(uuid(7), { id: uuid(7), ws: null, detached: { reason: 'client_timeout', at: beat, until: beat + 15000 } });
  signIn(store, alice, local(before, '23:50'), local(day, '00:10'), { platform: 'windows' });                    // began the day before
  signIn(store, bob, local(day, '09:00'), null, { token: hash(21), platform: 'android' });                       // signed in still
  signIn(store, bob, local(day, '07:00'), null, { source: 'audit' });                                            // an older record: no end, and no live sign-in behind it
  signIn(store, alice, local(before, '20:00'), local(day));                                                      // ended as the day began
  signIn(store, alice, local(before, '08:00'), null, { token: hash(22) });                                       // signed in since the day before
  signIn(store, bob, local(after), local(after, '01:00'));                                                       // began as the day ended
  signIn(store, bob, local(day, '13:00'), local(day, '14:00'), { reason: 'session_idle_timeout', estimated: 1, source: 'audit' });
  signIn(store, bob, month, local(day, '02:00'));                                                                // closed, began more than 31 days before the day
  const C = (account, desktopId, desktopName, start, end, more = {}) => ({ kind: 'connection', account, desktopId, desktopName, startedAt: isoOf(start), endedAt: end === null ? null : isoOf(end), live: end === null, estimated: false, endReason: end === null ? null : 'client_stopped', platform: null, ...more });
  const L = (account, start, end, more = {}) => ({ kind: 'login', account, startedAt: isoOf(start), endedAt: end === null ? null : isoOf(end), live: end === null, estimated: false, endReason: end === null ? null : 'logout', platform: null, ...more });
  const lost = { estimated: true, endReason: 'unknown' }, brief = spans => spans.map(span => [span.kind, span.account, span.startedAt, span.endedAt]), line = span => [span.kind, span.account, span.startedAt, span.endedAt];
  const expected = [
    C('bob', 'pve-150', 'pve-150', long + 9 * HOUR, null),
    C('alice', 'pve-149', 'pve-149', long + 10 * HOUR, local(day, '05:00'), lost),
    L('alice', local(before, '08:00'), null),
    C('alice', 'pve-149', '디자인 1', local(before, '23:00'), local(day, '00:30'), { platform: 'windows' }),
    L('alice', local(before, '23:50'), local(day, '00:10'), { platform: 'windows' }),
    C('bob', 'pve-149', 'pve-149', local(day, '06:00'), local(day, '06:30'), { estimated: true, endReason: 'client_timeout' }),
    L('bob', local(day, '09:00'), null, { platform: 'android' }),
    C('bob', 'pve-150', '개발 1', local(day, '10:00'), null, { platform: 'android' }),
    C('alice', 'pve-150', 'pve-150', local(day, '11:00'), local(day, '11:20'), lost),
    L('bob', local(day, '13:00'), local(day, '14:00'), { estimated: true, endReason: 'session_idle_timeout' }),
    C('alice', 'pve-149', 'pve-149', local(day, '23:30'), local(after, '00:30')),
  ];
  const timeline = usageTimeline(store, relay, { day }, now);
  assert.deepEqual(brief(timeline.spans), expected.map(line), 'what touches the day, by its start');
  assert.deepEqual(timeline, { protocol: 'usage-v1', timeZone: Intl.DateTimeFormat().resolvedOptions().timeZone, utcOffsetMinutes: -new Date(now).getTimezoneOffset(), day,
    start: isoOf(dayStart(day)), end: isoOf(dayStart(day, 1)), now: isoOf(now), truncated: false, spans: expected });
  for (const secret of [hash(21), hash(22), uuid(2)]) assert.equal(JSON.stringify(timeline).includes(secret), false, 'neither a sign-in\'s token hash nor a session id');
  // The day before: what ended as the next day began was there to its last moment; the month-old ones began within its 31 days.
  assert.deepEqual(brief(usageTimeline(store, relay, { day: before }, now).spans), [
    C('bob', 'pve-150', 'pve-150', long + 9 * HOUR, null), C('alice', 'pve-149', 'pve-149', long + 10 * HOUR, local(day, '05:00')),
    C('bob', 'pve-149', 'pve-149', month, local(day, '01:00')), L('bob', month, local(day, '02:00')), L('alice', local(before, '08:00'), null),
    C('bob', 'pve-149', 'pve-149', local(before, '20:00'), local(before, '21:00')), L('alice', local(before, '20:00'), local(day)),
    C('alice', 'pve-150', 'pve-150', local(before, '22:00'), local(day)), C('alice', 'pve-149', '디자인 1', local(before, '23:00'), local(day, '00:30')), L('alice', local(before, '23:50'), local(day, '00:10')),
  ].map(line));
  // The day after, nine hours old: what began as it began, what came over midnight and what still runs.
  assert.deepEqual(brief(usageTimeline(store, relay, { day: after }, now).spans), [
    C('bob', 'pve-150', 'pve-150', long + 9 * HOUR, null), L('alice', local(before, '08:00'), null), L('bob', local(day, '09:00'), null), C('bob', 'pve-150', '개발 1', local(day, '10:00'), null),
    C('alice', 'pve-149', 'pve-149', local(day, '23:30'), local(after, '00:30')), C('bob', 'pve-149', 'pve-149', local(after), local(after, '01:00')), L('bob', local(after), local(after, '01:00')),
  ].map(line));
  store.close();
});

// The recorder writes a connection's heartbeat every 20 s (UsageRecorder.heartbeatMs), so in the first seconds of a
// day the last heartbeat of a connection that runs over midnight is still the day before's. The relay holds it: it
// runs, and it is on the new day (the summary and 내역 count a held connection up to now whatever its heartbeat).
test('timeline: a connection that runs over midnight is on the new day from its first moment', () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), day = '2026-11-10', now = local(day) + 10000;
  connection(store, 1, f.id('alice'), 'pve-149', local('2026-11-09', '23:00'), null, { seen: local(day) - 5000 });
  connection(store, 2, f.id('bob'), 'pve-150', dayStart(day, -40) + 9 * HOUR, null, { seen: local(day) - 5000 });     // and one that began more than 31 days before
  for (const n of [1, 2]) relay.sessions.set(uuid(n), { id: uuid(n), ws: {} });
  assert.deepEqual(usageTimeline(store, relay, { day }, now).spans.map(span => [span.kind, span.account, span.startedAt, span.endedAt, span.live]),
    [['connection', 'bob', isoOf(dayStart(day, -40) + 9 * HOUR), null, true], ['connection', 'alice', isoOf(local('2026-11-09', '23:00')), null, true]]);
  store.close();
});

test('timeline: nothing touches a day that has not begun', () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), now = local('2026-11-10', '12:00');
  connection(store, 1, f.id('alice'), 'pve-149', local('2026-11-10', '10:00'), null, { seen: now - 5000 }); relay.sessions.set(uuid(1), { id: uuid(1), ws: {} });
  signIn(store, f.id('alice'), local('2026-11-10', '09:00'), null, { token: hash(21) });
  assert.deepEqual(usageTimeline(store, relay, { day: '2026-11-10' }, now).spans.map(span => [span.kind, span.live]), [['login', true], ['connection', true]], 'today: both run');
  assert.deepEqual(usageTimeline(store, relay, { day: '2026-11-11' }, now).spans.map(span => [span.kind, span.account, span.startedAt]), [], 'tomorrow: neither has reached it');
  store.close();
});

test('timeline: at most 4000 of each kind, and it says when there were more', () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), relay = fakeRelay(), day = '2026-10-20', from = local(day, '01:00'), now = local('2026-11-10', '09:00'), step = 10000;
  assert.equal(usageTimelineRows, 4000);
  const row = store.db.prepare("INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at,end_reason) VALUES(?,?,'pve-149','디자인 1','stream',?,?,?,'client_stopped')");
  const connect = n => row.run(uuid(n + 1), alice, from + n * step, from + n * step + 5000, from + n * step + 5000);
  const counted = () => { const timeline = usageTimeline(store, relay, { day }, now), of = kind => timeline.spans.filter(span => span.kind === kind); return [timeline.truncated, of('connection').length, of('login').length, of('connection').at(-1).startedAt]; };
  store.transaction(() => { for (let n = 0; n < usageTimelineRows; n++) connect(n); });
  assert.deepEqual(counted(), [false, usageTimelineRows, 0, isoOf(from + (usageTimelineRows - 1) * step)], 'exactly as many as it gives: all of them');
  connect(usageTimelineRows);
  assert.deepEqual(counted(), [true, usageTimelineRows, 0, isoOf(from + (usageTimelineRows - 1) * step)], 'one more: the earliest 4000, and it says so');
  store.db.prepare('DELETE FROM usage_connections WHERE session_id=?').run(uuid(usageTimelineRows + 1));
  const login = store.db.prepare("INSERT INTO usage_logins(user_id,started_at,ended_at,end_reason) VALUES(?,?,?,'logout')");
  store.transaction(() => { for (let n = 0; n < usageTimelineRows; n++) login.run(alice, from + n * step, from + n * step + 5000); });
  assert.deepEqual(counted().slice(0, 3), [false, usageTimelineRows, usageTimelineRows]);
  login.run(alice, from + usageTimelineRows * step, from + usageTimelineRows * step + 5000);
  assert.deepEqual(counted().slice(0, 3), [true, usageTimelineRows, usageTimelineRows], 'sign-ins are counted by themselves');
  const next = usageTimeline(store, relay, { day: '2026-10-21' }, now);
  assert.deepEqual([next.truncated, next.spans], [false, []], 'a day is counted by itself');
  // Connections still open from more than 31 days before the day are looked for apart from the rest: 200 at most, the earliest.
  const early = dayStart(day, -40), held = n => uuid(900000 + n);
  store.transaction(() => { for (let n = 0; n <= 200; n++) { row.run(held(n), alice, early + n * step, now - 5000, null); relay.sessions.set(held(n), { id: held(n), ws: {} }); } });
  const open = usageTimeline(store, relay, { day: '2026-10-21' }, now).spans;
  assert.deepEqual([open.length, open.every(span => span.kind === 'connection' && span.live && span.endedAt === null), open[0].startedAt, open.at(-1).startedAt], [200, true, isoOf(early), isoOf(early + 199 * step)]);
  store.close();
});

test('timeline: a day that is not one is refused, and the route takes timeline/<day> and nothing after it', async () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), now = local('2026-11-10', '12:00');
  connection(store, 1, f.id('alice'), 'pve-149', local('2026-11-10', '09:00'), local('2026-11-10', '10:00'));
  for (const day of ['2026-02-30', '2026-13-01', '2026-00-10', '2026-11-00', '2026-1-1', '2026-11-10T00:00', ' 2026-11-10', '2026/11/10', 'x', '', undefined, null, 20261110, '1999-12-31', '2201-01-01'])
    assert.equal(usageTimeline(store, relay, { day }, now), null, String(day));
  assert.equal(usageTimeline(store, relay, { day: '2028-02-29' }, now).day, '2028-02-29');
  const routed = await usageRoute(store, relay, 'timeline/2026-11-10');
  assert.deepEqual([routed.protocol, routed.day, routed.start, routed.end, routed.spans], ['usage-v1', '2026-11-10', isoOf(dayStart('2026-11-10')), isoOf(dayStart('2026-11-11')), usageTimeline(store, relay, { day: '2026-11-10' }, now).spans]);
  assert.equal(routed.spans.length, 1); assert.ok(Math.abs(Date.parse(routed.now) - Date.now()) < 5000);
  assert.deepEqual((await usageRoute(store, relay, 'timeline/2026-11-09')).spans, []);
  for (const tail of ['timeline/2026-02-30', 'timeline/1999-12-31', 'timeline/2026-13-01']) await assert.rejects(usageRoute(store, relay, tail), { status: 400, code: 'invalid_usage_range' }, tail);
  for (const tail of ['timeline', 'timeline/', 'timeline/2026-11-10/', 'timeline/2026-11-10/2026-11-10', 'timeline/2026-11-10/page/1', 'timeline/20261110', 'timeline/2026-1-1', 'timelines/2026-11-10', ' timeline/2026-11-10', 'timeline/2026-11-10\n'])
    await assert.rejects(usageRoute(store, relay, tail), { status: 404, code: 'not_found' }, JSON.stringify(tail));
  store.close();
});

test('the timeline and the new figures over HTTP: the administrator page and an administrator\'s app, nobody else', async t => {
  const f = await broker(t), today = dayKey(Date.now()), path = '/usage/timeline/' + today;
  const app = newToken(); f.store.createSession(f.store.findUser('admin'), tokenHash(app), Date.now(), 3600000, 'client', {});
  const get = async (path, token, method = 'GET') => {
    const response = await fetch(f.base + '/api/v1' + path, { method, headers: token ? { Authorization: 'Bearer ' + token } : {} });
    return { status: response.status, text: await response.text(), get body() { return JSON.parse(this.text); } };
  };
  // The administrator page.
  assert.equal((await f.admin('GET', path, { cookie: null })).status, 401); assert.equal((await f.admin('GET', path, { cookie: f.tokens.alice })).status, 401); assert.equal((await f.admin('POST', path)).status, 405);
  const page = await f.admin('GET', path);
  assert.equal(page.status, 200, page.text);
  assert.deepEqual(Object.keys(page.body).sort(), ['day', 'end', 'now', 'protocol', 'spans', 'start', 'timeZone', 'truncated', 'utcOffsetMinutes']);
  assert.deepEqual([page.body.protocol, page.body.day, page.body.start, page.body.end, page.body.truncated], ['usage-v1', today, isoOf(dayStart(today)), isoOf(dayStart(today, 1)), false]);
  assert.deepEqual(page.body.spans.map(span => [span.kind, span.account, span.endedAt, span.live, span.endReason]).sort(), [['login', 'admin', null, true, null], ['login', 'alice', null, true, null]], 'the two apps that are signed in, not the administrator page');
  // An administrator's app reads the same; a person's app, the page's cookie as a token and nobody at all read nothing.
  assert.equal((await get(path, null)).status, 401); assert.equal((await get(path, f.tokens.admin)).status, 401); assert.equal((await get(path, app, 'POST')).status, 405);
  const person = await get(path, f.tokens.alice);
  assert.deepEqual([person.status, person.body.error.code], [403, 'administrator_required']);
  const mine = await get(path, app), still = ({ now, ...value }) => value;
  assert.equal(mine.status, 200, mine.text); assert.deepEqual(still(mine.body), still(page.body), 'the answer the page gets');
  for (const text of [page.text, mine.text]) for (const secret of [f.tokens.admin, f.tokens.alice, app, tokenHash(app), tokenHash(f.tokens.alice), f.hostToken]) assert.equal(text.includes(secret), false);
  for (const read of [target => f.admin('GET', target), target => get(target, app)]) {
    for (const bad of ['/usage/timeline/2026-02-30', '/usage/timeline/1999-12-31']) { const refused = await read(bad); assert.deepEqual([refused.status, refused.body.error.code], [400, 'invalid_usage_range'], bad); }
    for (const none of ['/usage/timeline', '/usage/timeline/', `/usage/timeline/${today}/`, `/usage/timeline/${today}/${today}`, `/usage/timeline/${today}/page/1`]) assert.equal((await read(none)).status, 404, none);
    assert.equal((await read(path + '?x=1')).status, 400);
  }
  assert.equal((await get('/usage/timeline/2026-02-30', f.tokens.alice)).status, 403, 'a person learns nothing from the path');
  // The app is told the level these reads belong to.
  assert.equal(usageAppLevel, 2); assert.equal((await get('/desktops', app)).body.features.monitoring, usageAppLevel); assert.equal('monitoring' in (await get('/desktops', f.tokens.alice)).body.features, false);
  // The summary's new figures as they go over the wire, with nobody connected yet.
  const summary = (await get(`/usage/summary/${today}/${today}`, app)).body;
  assert.deepEqual([summary.weekHours.length, total(summary.weekHours), summary.peak, summary.dailyPeak, shares(summary)], [168, 0, { count: 0, at: null }, [0], {}]);
  // A connection: its figures in 지금 before the Host has said anything, and its line in the day.
  const connect = await f.client('POST', '/desktops/pve-149/connect', {});
  assert.equal(connect.status, 200, JSON.stringify(connect.body));
  const ws = new WebSocket(f.base.replace('http:', 'ws:') + '/api/v1/sessions/' + connect.body.sessionId, { headers: { Authorization: 'Bearer ' + f.tokens.alice }, perMessageDeflate: false });
  await once(ws, 'open'); await f.reply('session.start');
  const live = await until(async () => { const value = (await get('/usage/live', app)).body; return value.connections.length ? value : null; }, 'live connection');
  assert.deepEqual(live.connections.map(c => [c.sessionId, c.screens, c.fps, c.kbps]), [[connect.body.sessionId, [], null, null]]);
  const running = (await get(path, app)).body.spans.filter(span => span.kind === 'connection');
  assert.deepEqual(running.map(({ startedAt, ...span }) => span), [{ kind: 'connection', account: 'alice', desktopId: 'pve-149', desktopName: 'TESTER', endedAt: null, live: true, estimated: false, endReason: null, platform: 'android' }], 'the platform of the sign-in it came from');
  assert.ok(Math.abs(Date.now() - Date.parse(running[0].startedAt)) < 5000);
  ws.close(); await once(ws, 'close');
  const ended = await until(async () => { const span = (await get(path, app)).body.spans.find(value => value.kind === 'connection'); return span?.live === false ? span : null; }, 'ended connection');
  assert.deepEqual([ended.estimated, ended.endReason, Date.parse(ended.endedAt) >= Date.parse(ended.startedAt)], [false, 'client_disconnected', true]);
});

// The real relay with one picture, as session-carry.test.mjs builds it: a Host and a client that speak as the real
// ones do, and a second server that takes the stream up from the first (restart-resume-v1).
async function streamingBroker(t) {
  const directory = mkdtempSync(join(tmpdir(), 'multitap-usage-carry-')), store = new Store(':memory:'), vault = new Vault(randomBytes(32)), peers = [];
  store.addUser({ name: 'alice', role: 'user', passwordHash: 'fixture-unused' });
  store.syncProxmox([{ vmid: 171, node: 'fixture', name: 'VM 171', status: 'running' }], 'fixture');
  const all = keys => Object.fromEntries(keys.map(key => [key, true]));
  store.assign('alice', peerDesktop); store.updateAssignmentPolicy('alice', peerDesktop, { devicePolicy: all(devicePolicyKeys), clipboardPolicy: all(clipboardPolicyKeys) }, 'fixture');
  const alice = newToken(), hostToken = newToken(), code = newToken();
  store.createSession(store.findUser('alice'), tokenHash(alice), Date.now(), 3600000, 'client');
  store.issueEnrollment(peerDesktop, peerMachine, tokenHash(code), 'fixture');
  store.consumeEnrollment(tokenHash(code), peerMachine, { hostname: 'Fixture', version: '9.0.0', tokenHash: tokenHash(hostToken) });
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture-only' }), 'fixture');
  const f = { store, alice, hostToken, peers, server: null }; opening(f);
  f.start = async () => {
    const server = f.server = await buildServer({ store, vault, proxmox: { consoleIdentity: async () => ({}) }, publicOrigin: 'https://usage-carry.example', logger: { error: value => assert.fail(value) },
      relayOptions: { authorizationMs: 20, carried: takeCarried(directory), udp: { host: '127.0.0.1', port: f.udpPort ?? 0, media: true, relays: { host: [{ host: '127.0.0.1', port: 9 }], client: [{ host: '127.0.0.1', port: 9 }] } } } });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); f.base = '127.0.0.1:' + server.address().port;
    await peerUntil(() => server.relay.udp.running); f.udpPort = server.relay.udp.port;
  };
  // As index.mjs does when the process is told to stop, and the next one starts.
  f.restart = async () => { const { server } = f; f.server = null; const count = server.relay.carry(value => saveCarried(directory, value)); await new Promise(resolve => server.close(resolve)); await f.start(); return count; };
  t.after(async () => { for (const ws of peers) ws.terminate(); if (f.server) await new Promise(resolve => f.server.close(resolve)); store.close(); rmSync(directory, { recursive: true, force: true }); });
  await f.start();
  return f;
}

test('the real relay keeps what the Host says of one picture; over a restart of the server the size stays and the rate begins anew', async t => {
  const f = await streamingBroker(t), first = await f.host(), s = await streaming(f, first), size = [{ width: 1920, height: 1080 }];
  const shown = () => { const { connections } = usageLive(f.store, f.server.relay); assert.equal(connections.length, 1); return [connections[0].sessionId, connections[0].screens, connections[0].fps, connections[0].kbps]; };
  assert.deepEqual(shown(), [s.id, size, null, null], 'the Host has said the size of its picture, and no rate yet');
  first.json({ type: 'stream.stats', capturedFps: 60, encodedFps: 58, bitrateKbps: 8560 });
  const passed = await s.client.take(type('stream.stats'));
  assert.deepEqual([passed.capturedFps, passed.encodedFps, passed.bitrateKbps], [60, 58, 8560], 'the client is told as before');
  assert.deepEqual(shown(), [s.id, size, 58, 8560]);
  const before = f.server.relay.sessions.get(s.id);
  assert.deepEqual(before.usagePicture, size); assert.equal(typeof before.usageStats, 'object');
  assert.deepEqual(unknownFields(before), [], 'a stream that has both is still one the next server can take up');
  assert.equal(await f.restart(), 1);
  const after = f.server.relay.sessions.get(s.id);
  assert.deepEqual(after.usagePicture, size, 'the Host says the size only when it changes: it is carried'); assert.equal('usageStats' in after, false, 'the rate is not');
  assert.deepEqual(shown(), [s.id, size, null, null], 'both sides are away');
  const second = await returning(f, s), client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed'));
  assert.deepEqual(shown(), [s.id, size, null, null], 'back, and the Host has not said a rate again');
  second.json({ type: 'stream.stats', capturedFps: 30, encodedFps: 24, bitrateKbps: 900 }); await client.take(type('stream.stats'));
  assert.deepEqual(shown(), [s.id, size, 24, 900]);
});

test('two screens through the real relay: both sizes from its track state, the fastest screen\'s rate and all the bits together', async t => {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), origin = 'https://usage-tracks.invalid', token = newToken(), hostToken = newToken(), code = newToken();
  store.addUser({ name: 'alice', passwordHash: 'fixture' });
  store.syncProxmox([{ vmid: 170, node: 'fixture', name: 'Two screens', status: 'running' }], 'fixture'); store.assign('alice', 'pve-170');
  store.createSession(store.findUser('alice'), tokenHash(token), Date.now(), 60000);
  store.issueEnrollment('pve-170', peerMachine, tokenHash(code), 'fixture'); store.consumeEnrollment(tokenHash(code), peerMachine, { hostname: 'fixture', version: '9.0.0', tokenHash: tokenHash(hostToken) });
  const relay = new Relay({ store, vault, publicOrigin: origin, authorizationMs: 10, heartbeatMs: 10000 }), server = createServer(); relay.attach(server);
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const f = { base: '127.0.0.1:' + server.address().port, alice: token, hostToken, peers: [] }; opening(f);
  t.after(async () => { for (const ws of f.peers) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const host = await f.host({ service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, videoTrackProtocol: 'tracks-v1', trackViewportProvisioning: true, monitors: trackRequests.map(track => ({ id: track.id, width: track.width, height: track.height, primary: track.id === '0' })) });
  const session = relay.connect(store.findUser('alice'), tokenHash(token), 'pve-170', 'stream', trackOptions, undefined, undefined, { mediaProtocol: 'tracks-v1', tracks: trackRequests });
  const client = await f.client(session.sessionId, {}), start = await host.take(type('session.start'));
  const shown = () => { const { connections } = usageLive(store, relay); assert.equal(connections.length, 1); return [connections[0].screens, connections[0].fps, connections[0].kbps]; };
  assert.deepEqual(shown(), [[], null, null], 'two screens asked for, none said yet');
  const source = await f.open(new URL(start.tunnelUrl, origin).pathname, 'Host ' + hostToken);
  source.json(trackInfo(session.sessionId)); await client.take(type('stream.tracks.info'));
  const sizes = trackRequests.map(track => ({ width: track.width, height: track.height }));
  assert.deepEqual(sizes, [{ width: 640, height: 360 }, { width: 800, height: 600 }]); assert.deepEqual(shown(), [sizes, null, null]);
  source.json({ type: 'stream.tracks.stats', sessionId: session.sessionId, topologyEpoch: 1, measuredMs: 1000, tracks: [{ id: '0', epoch: 1, capturedFps: 30, encodedFps: 24, bitrateKbps: 9000 }, { id: '1', epoch: 1, capturedFps: 60, encodedFps: 60, bitrateKbps: 3000 }] });
  assert.deepEqual((await client.take(type('stream.tracks.stats'))).tracks.map(row => [row.id, row.encodedFps, row.bitrateKbps]), [['0', 24, 9000], ['1', 60, 3000]], 'the client is told as before');
  assert.deepEqual(shown(), [sizes, 60, 12000]);
  // One picture's words on the Host's own channel say nothing about a stream of two screens.
  host.json({ type: 'stream.stats', capturedFps: 1, encodedFps: 1, bitrateKbps: 1 }); host.json({ type: 'stream.info', codec: 'h264', width: 320, height: 200, sourceWidth: 320, sourceHeight: 200, fpsTarget: 30 });
  host.json({ type: 'host.heartbeat' }); await host.take(type('host.heartbeat.ack'));
  assert.deepEqual(shown(), [sizes, 60, 12000]);
});

test('live: a connection whose Host is away has no rate either', () => {
  const f = fixture(), { store } = f, relay = fakeRelay(), now = Date.now();
  const add = (n, extra) => { const session = relaySession(f, n, 'alice', 'pve-149', extra); relay.sessions.set(session.id, session); noteStreamPicture(session, { width: 1920, height: 1080 }); noteStreamStats(session, 60, 9000, now - 1000); return session; };
  const gone = add(1, { hostHeld: { at: now - 500, until: now + 14500 } }), track = add(2, { trackHeld: { at: now - 500, until: now + 14500 } }); add(3, {});
  const figures = () => Object.fromEntries(usageLive(store, relay, now).connections.map(c => [c.sessionId, [c.screens.length, c.fps, c.kbps]]));
  assert.deepEqual(figures(), { [uuid(1)]: [1, null, null], [uuid(2)]: [1, null, null], [uuid(3)]: [1, 60, 9000] });
  gone.hostHeld = null; track.trackHeld = null;
  assert.deepEqual(figures(), { [uuid(1)]: [1, 60, 9000], [uuid(2)]: [1, 60, 9000], [uuid(3)]: [1, 60, 9000] }, 'the Host is back within its last word\'s time');
  store.close();
});

test('timeline: more connections open since long before than it looks for, and it says so', () => {
  const f = fixture(), { store } = f, alice = f.id('alice'), relay = fakeRelay(), day = '2026-10-21', now = local('2026-11-10', '09:00'), early = dayStart(day, -40);
  assert.equal(usageTimelineOldOpen, 200);
  const row = store.db.prepare("INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at) VALUES(?,?,'pve-149','디자인 1','stream',?,?)");
  store.transaction(() => { for (let n = 0; n < usageTimelineOldOpen; n++) { row.run(uuid(n + 1), alice, early + n * 1000, now - 5000); relay.sessions.set(uuid(n + 1), { id: uuid(n + 1), ws: {} }); } });
  const read = () => { const timeline = usageTimeline(store, relay, { day }, now); return [timeline.truncated, timeline.spans.length]; };
  assert.deepEqual(read(), [false, usageTimelineOldOpen], 'exactly as many: all of them');
  row.run(uuid(900), alice, early + 900 * 1000, now - 5000); relay.sessions.set(uuid(900), { id: uuid(900), ws: {} });
  assert.deepEqual(read(), [true, usageTimelineOldOpen]);
  // One of them the relay no longer holds, last heard before the day: it does not touch the day, so nothing is cut.
  relay.sessions.delete(uuid(7)); store.db.prepare('UPDATE usage_connections SET last_seen_at=? WHERE session_id=?').run(dayStart(day) - 1, uuid(7));
  assert.deepEqual(read(), [false, usageTimelineOldOpen]);
  store.close();
});

test('summary: on a day whose clock changes, the hours of the week are those of the wall clock', async t => {
  // New York, 2026: on 03-08 the clock goes from 02:00 to 03:00 (23 hours), on 11-01 from 02:00 back to 01:00 (25).
  process.env.TZ = 'America/New_York';
  t.after(() => { process.env.TZ = 'Asia/Seoul'; });
  assert.equal(Intl.DateTimeFormat().resolvedOptions().timeZone, 'America/New_York');
  const wall = (year, month, day, hour, minute = 0) => new Date(year, month - 1, day, hour, minute).getTime();
  const f = fixture(), { store } = f, alice = f.id('alice'), relay = fakeRelay();
  assert.deepEqual([dayStart('2026-03-08', 1) - dayStart('2026-03-08'), dayStart('2026-11-01', 1) - dayStart('2026-11-01')], [23 * HOUR, 25 * HOUR]);
  connection(store, 1, alice, 'pve-149', wall(2026, 3, 8, 9), wall(2026, 3, 8, 10));               // after the hour that is skipped
  connection(store, 2, alice, 'pve-149', wall(2026, 3, 8, 1, 30), wall(2026, 3, 8, 3, 30));        // over it: one hour passes, not two
  connection(store, 3, alice, 'pve-149', wall(2026, 3, 8, 23), wall(2026, 3, 9, 0, 30));           // the last hour, into Monday
  const spring = await usageSummary(store, relay, { from: '2026-03-08', to: '2026-03-09' }, wall(2026, 3, 10, 0));
  assert.deepEqual(spring.weekHours, weekOf({ [SUN + 1]: 30, [SUN + 3]: 30, [SUN + 9]: 60, [SUN + 23]: 60, [MON + 0]: 30 }));
  assert.equal(total(spring.weekHours), spring.totals.connectedMs);
  const first = dayStart('2026-11-01');
  connection(store, 4, alice, 'pve-149', first + 30 * MIN, first + 3 * HOUR + 30 * MIN);           // 00:30 to the second 02:30... by the wall clock 00:30 → 01:00 twice → 02:30
  connection(store, 5, alice, 'pve-149', wall(2026, 11, 1, 9), wall(2026, 11, 1, 10));
  connection(store, 6, alice, 'pve-149', wall(2026, 11, 1, 23), wall(2026, 11, 1, 23, 30));
  const autumn = await usageSummary(store, relay, { from: '2026-11-01', to: '2026-11-01' }, wall(2026, 11, 3, 0));
  assert.deepEqual(autumn.weekHours, weekOf({ [SUN + 0]: 30, [SUN + 1]: 120, [SUN + 2]: 30, [SUN + 9]: 60, [SUN + 23]: 30 }), 'the hour that comes twice has both');
  assert.equal(total(autumn.weekHours), autumn.totals.connectedMs);
  assert.deepEqual([autumn.timeZone, autumn.dailyPeak, autumn.peak.count], ['America/New_York', [1], 1]);
  store.close();
});
