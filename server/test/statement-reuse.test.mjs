// statement-reuse.mjs: the store compiles each SQL text once. A statement compiled for every use was left for
// the memory cleaning to free, 21,800 at a time, and the thread that relays input stood for 33 to 167 ms.
// These tests hold what the reuse must not change: a file is free after close, a setting or an iteration
// stays with the one that asked for it, a PRAGMA is carried out every time, a schema change is seen.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, rm } from 'node:fs/promises';
import { existsSync, readdirSync, renameSync, rmSync, unlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { DatabaseSync, StatementSync, backup } from 'node:sqlite';
import { Store } from '../src/store.mjs';
import { ReusingDatabase, statementLimit } from '../src/statement-reuse.mjs';
import { recordsFileName } from '../src/records.mjs';
import { receiveClientDiagnostics, clientDiagnostics, clientDiagnosticCount } from '../src/client-diagnostics.mjs';
import { recordHostEventHistory, hostEventHistory, hostEventCount, safeDiagnosticReport } from '../src/host-diagnostics.mjs';
import { pruneStep } from '../src/retention.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

// Every statement node:sqlite compiles while `action` runs, whoever asks for it: the count is the same
// question for a store that reuses its statements and for one that does not.
function compiledBy(action) {
  const prepare = DatabaseSync.prototype.prepare; let compiled = 0;
  DatabaseSync.prototype.prepare = function (...values) { compiled++; return prepare.apply(this, values); };
  try { action(); } finally { DatabaseSync.prototype.prepare = prepare; }
  return compiled;
}
// Statements closed by their user while `action` runs.
function closedBy(action) {
  const close = StatementSync.prototype.close; let closed = 0;
  StatementSync.prototype.close = function () { closed++; return close.call(this); };
  try { action(); } finally { StatementSync.prototype.close = close; }
  return closed;
}
const memory = () => { const db = new ReusingDatabase(':memory:'); db.exec('CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT UNIQUE)'); return db; };
async function folder(t) {
  const directory = await mkdtemp(join(tmpdir(), 'multitap-statements-'));
  t.after(() => rm(directory, { recursive: true, force: true }));
  return { directory, path: join(directory, 'broker.sqlite'), records: join(directory, recordsFileName) };
}
let sequence = 0;
const batch = (desktopId = 'pve-149') => ({ protocol: 'client-diagnostics-v1', runId: 'c'.repeat(32), sequence: ++sequence, version: '1.1.111',
  events: [{ time: new Date().toISOString(), event: 'streamStats', desktopId, mode: 'stream', sessionId: '614c03e4-5595-4d77-a075-f6a61cfc4e8b', values: { samples: 30, decodeFps10: 598 } }] });
const started = Date.now();
const hostReport = numbers => safeDiagnosticReport({ protocol: 'host-diagnostics-v1', source: 'host-service', version: '1.1.112', collectedAt: new Date(started).toISOString(), interactiveSession: true, consoleSession: true, captureAvailable: true,
  display: { observed: true, observationAgeMs: 0, installed: true, deviceReady: true, owned: true, activeDisplay: true, configurationPending: false, recoveryRequired: false, rebootRequired: false, remoteSession: false, monitorCount: 0, width: 0, height: 0, reason: '' },
  native: { available: false }, events: numbers.map(number => ({ time: new Date(started + number).toISOString(), event: 'hostAction', values: { action: 250, stage: 31, ok: true, items: number } })) });
// A store as the broker has it: accounts, desktops with a Host each, a sign-in.
function filled(store) {
  for (const name of ['alice', 'bob']) store.addUser({ name, passwordHash: 'fixture' });
  const vms = [149, 150, 151, 152];
  store.syncProxmox(vms.map(vmid => ({ vmid, node: 'n', name: 'VM' + vmid, status: 'running' })), 'fixture');
  const hosts = vms.map((vmid, index) => {
    const code = newToken(), machine = `00000000-1234-1234-1234-00000000000${index}`, hash = tokenHash(newToken());
    store.issueEnrollment('pve-' + vmid, machine, tokenHash(code), 'fixture');
    store.consumeEnrollment(tokenHash(code), machine, { hostname: 'fixture', version: '1.1.112', tokenHash: hash });
    store.assign('alice', 'pve-' + vmid);
    return { id: store.db.prepare('SELECT id FROM hosts WHERE desktop_id=?').get('pve-' + vmid).id, hash };
  });
  const alice = store.findUser('alice'), session = tokenHash(newToken());
  store.createSession(alice, session, Date.now(), 3600000);
  return { alice, session, hosts };
}

test('The frequent paths of the broker compile no statement once each has run', async t => {
  const f = await folder(t), store = new Store(f.path, { records: f.records });
  try {
    const { alice, session, hosts } = filled(store);
    let events = 0;
    const paths = {
      'a batch of app records': () => receiveClientDiagnostics(store, alice, batch()),
      'the events of a Host': () => recordHostEventHistory(store, hosts[0].id, hostReport([++events, ++events])),
      'the sign-in check and the list of desktops': () => { assert.equal(store.authenticate(session)?.id, alice.id); assert.equal(store.listDesktops(alice.id).length, 4); },
      'the check of a session and its Host': () => { assert.ok(store.assignedDesktop(alice.id, 'pve-149', { existsOnly: true })); assert.ok(store.authenticateHost(hosts[0].hash)); store.clipboardPolicy(alice.id, 'pve-149'); store.devicePolicy(alice.id, 'pve-149'); },
      'a setting, a Host seen, the history of a Host': () => { store.setting('proxmox_sync'); store.hostSeen(hosts[0].id, Date.now(), '1.1.112'); hostEventHistory(store, hosts[0].id); hostEventCount(store, hosts[0].id); clientDiagnosticCount(store, alice.id); },
      'a step of the retention sweep': () => { pruneStep(store, Date.now()); },
    };
    for (const [name, path] of Object.entries(paths)) {
      for (let i = 0; i < 3; i++) path();
      const compiled = compiledBy(() => { for (let i = 0; i < 25; i++) path(); });
      assert.equal(compiled, 0, `${name}: ${compiled} statements compiled in 25 calls`);
    }
    // The administrator's view of the records reads row by row: a statement of its own for each read, closed
    // when the read ends, so none of them waits for the memory cleaning either.
    clientDiagnostics(store, null); clientDiagnostics(store, 'pve-149');
    const before = { ...store.db.statements };
    const closed = closedBy(() => { for (let i = 0; i < 10; i++) { clientDiagnostics(store, null); clientDiagnostics(store, 'pve-149'); } });
    assert.equal(store.db.statements.compiled - before.compiled, 40);
    assert.equal(closed, 40, 'each read closes its statement');
    assert.equal(store.db.statements.closed - before.closed, 40);
    assert.equal(store.db.statements.kept, before.kept);
  } finally { store.close(); }
});

test('A reused statement reads what the database holds now, and binds nothing of the use before', () => {
  const db = memory();
  try {
    const count = () => db.prepare('SELECT count(*) n FROM t').get().n;
    assert.equal(count(), 0);
    assert.deepEqual({ ...db.prepare('INSERT INTO t(b) VALUES(?)').run('one') }, { changes: 1, lastInsertRowid: 1 });
    assert.equal(count(), 1);
    assert.deepEqual({ ...db.prepare('INSERT INTO t(b) VALUES(?)').run('two') }, { changes: 1, lastInsertRowid: 2 });
    assert.equal(count(), 2);
    assert.equal(compiledBy(() => { for (let i = 0; i < 20; i++) { count(); db.prepare('INSERT INTO t(b) VALUES(?)').run('more' + i); } }), 0);
    assert.equal(count(), 22);
    // A value left out is NULL, never the value another caller of the same text gave.
    assert.deepEqual({ ...db.prepare('SELECT ? a, ? b').get('first', 'second') }, { a: 'first', b: 'second' });
    assert.deepEqual({ ...db.prepare('SELECT ? a, ? b').get('third') }, { a: 'third', b: null });
    assert.deepEqual({ ...db.prepare('SELECT ? a, ? b').get() }, { a: null, b: null });
    assert.deepEqual({ ...db.prepare('SELECT $a a, $b b').get({ $a: 1, $b: 2 }) }, { a: 1, b: 2 });
    assert.deepEqual({ ...db.prepare('SELECT $a a, $b b').get({ $b: 3 }) }, { a: null, b: 3 });
    assert.deepEqual(db.prepare('SELECT a FROM t WHERE a<=? ORDER BY a').all(2).map(row => row.a), [1, 2]);
    assert.deepEqual(db.prepare('SELECT a FROM t WHERE a<=? ORDER BY a').all(1).map(row => row.a), [1]);
    assert.equal(db.prepare('SELECT a FROM t WHERE a=?').sourceSQL, 'SELECT a FROM t WHERE a=?');
    assert.deepEqual(db.prepare('SELECT a AS first FROM t').columns().map(column => column.name), ['first']);
  } finally { db.close(); }
});

test('Every prepare returns an object of its own: a setting or a close stays with the one that asked', () => {
  const db = memory();
  try {
    db.prepare('INSERT INTO t(b) VALUES(?)').run('one');
    const sql = 'SELECT a FROM t WHERE a=1', held = db.prepare(sql), big = db.prepare(sql);
    assert.notEqual(held, big);
    big.setReadBigInts(true);
    assert.equal(big.get().a, 1n); assert.equal(big.all()[0].a, 1n);
    assert.equal(held.get().a, 1, 'the one prepared before it');
    assert.equal(db.prepare(sql).get().a, 1, 'the one prepared after it');
    const arrays = db.prepare(sql); arrays.setReturnArrays(true);
    assert.deepEqual(arrays.get(), [1]); assert.deepEqual({ ...db.prepare(sql).get() }, { a: 1 }); assert.equal(big.get().a, 1n);
    const named = 'SELECT $a a', strict = db.prepare(named); strict.setAllowBareNamedParameters(false);
    assert.throws(() => strict.get({ a: 1 }), /Unknown named parameter/);
    assert.equal(db.prepare(named).get({ a: 1 }).a, 1);
    const loose = db.prepare(named); loose.setAllowUnknownNamedParameters(true);
    assert.equal(loose.get({ $a: 2, $other: 3 }).a, 2);
    assert.throws(() => db.prepare(named).get({ $a: 2, $other: 3 }), /Unknown named parameter/);
    // A statement that is closed by one holder goes on for the others.
    const closing = db.prepare(sql); closing.close();
    assert.throws(() => closing.get(), /finalized/);
    assert.equal(held.get().a, 1); assert.equal(db.prepare(sql).get().a, 1);
    // What a test writes onto the object it got is not on the next one (device-policy.test.mjs counts reads so).
    const patched = db.prepare(sql); patched.get = () => 'patched';
    assert.equal(db.prepare(sql).get().a, 1);
    // Options make a statement of the caller's own; the plain one of the same text stays plain.
    assert.equal(db.prepare(sql, { readBigInts: true }).get().a, 1n); assert.equal(db.prepare(sql).get().a, 1);
    assert.equal(db.compile(sql) instanceof StatementSync, true);
  } finally { db.close(); }
});

test('Reading row by row: iterations of one text do not end one another, and each frees its statement at its end', () => {
  const db = memory();
  try {
    for (let i = 1; i <= 6; i++) db.prepare('INSERT INTO t(b) VALUES(?)').run('row' + i);
    const sql = 'SELECT a FROM t WHERE a>=? ORDER BY a';
    // The same text used again inside the loop, by get, by all and by a second loop.
    const seen = [];
    for (const row of db.prepare(sql).iterate(1)) {
      assert.equal(db.prepare(sql).get(row.a).a, row.a);
      assert.equal(db.prepare(sql).all(5).length, 2);
      const inner = []; for (const other of db.prepare(sql).iterate(5)) inner.push(other.a);
      assert.deepEqual(inner, [5, 6]);
      seen.push(row.a);
    }
    assert.deepEqual(seen, [1, 2, 3, 4, 5, 6]);
    // Two iterations of one prepared object at once, each from its own start.
    const statement = db.prepare(sql), first = statement.iterate(1), second = statement.iterate(4);
    assert.deepEqual([first.next().value.a, second.next().value.a, first.next().value.a, second.next().value.a, statement.get(6).a], [1, 4, 2, 5, 6]);
    assert.deepEqual([...first].map(row => row.a), [3, 4, 5, 6]); assert.deepEqual([...second].map(row => row.a), [6]);
    assert.deepEqual({ ...first.next() }, { done: true, value: null }, 'an iteration that is over stays over');
    // Each iteration closes the statement it read from: at the last row, when the loop is left, or when it fails.
    const before = { ...db.statements };
    assert.equal(closedBy(() => { for (const row of db.prepare(sql).iterate(1)) assert.ok(row.a); }), 1);
    assert.equal(closedBy(() => { for (const row of db.prepare(sql).iterate(1)) if (row.a === 2) break; }), 1);
    assert.equal(closedBy(() => { const rows = db.prepare(sql).iterate(1); rows.next(); assert.deepEqual({ ...rows.return() }, { done: true, value: null }); assert.equal(rows.next().done, true); }), 1);
    assert.equal(closedBy(() => assert.throws(() => db.prepare(sql).iterate(1, 2, 3), /column index out of range/)), 1);
    assert.equal(closedBy(() => assert.deepEqual(db.prepare(sql).iterate(5).map(row => row.a).toArray(), [5, 6])), 1, 'the methods of an iterator work on it');
    assert.deepEqual([db.statements.compiled - before.compiled, db.statements.closed - before.closed, db.statements.kept - before.kept], [5, 5, 0]);
    // An iteration that was left half way and never ended holds its own statement only: the text goes on for others,
    // and what it holds back is what it held back before the reuse (a VACUUM waits for it, and goes once it is ended).
    const left = db.prepare(sql).iterate(1); left.next();
    assert.equal(db.prepare(sql).get(3).a, 3);
    assert.throws(() => db.exec('VACUUM'), /SQL statements in progress/);
    left.return(); db.exec('VACUUM');
    // An object with a setting of its own iterates its own statement, as a StatementSync does.
    const big = db.prepare(sql); big.setReadBigInts(true);
    assert.deepEqual([...big.iterate(5)].map(row => row.a), [5n, 6n]);
    assert.deepEqual([...db.prepare(sql).iterate(5)].map(row => row.a), [5, 6]);
  } finally { db.close(); }
});

test('A PRAGMA, an ATTACH and a transaction statement are compiled for each use, and do each time what they say', async t => {
  const f = await folder(t), db = new ReusingDatabase(f.path);
  try {
    db.exec('CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT UNIQUE)');
    const pragma = name => Object.values(db.prepare('PRAGMA ' + name).get())[0];
    // SQLite sets these while it compiles the statement: one that is kept and run again would set nothing.
    for (const value of [0, 1, 0, 1]) { db.prepare('PRAGMA foreign_keys=' + (value ? 'ON' : 'OFF')).run(); assert.equal(pragma('foreign_keys'), value); db.prepare('PRAGMA foreign_keys=ON').run(); assert.equal(pragma('foreign_keys'), 1); }
    for (const value of [1, 2, 1, 2]) { db.prepare('PRAGMA synchronous=' + value).run(); assert.equal(pragma('synchronous'), value); db.exec('PRAGMA synchronous=0'); }
    for (const value of [1234, 5000, 1234]) { db.prepare('PRAGMA busy_timeout=' + value).get(); assert.equal(pragma('busy_timeout'), value); db.exec('PRAGMA busy_timeout=1'); }
    for (const value of [3, 4]) { db.exec('PRAGMA user_version=' + value); assert.equal(pragma('user_version'), value); }
    assert.equal(db.statements.kept, 0, 'none of them is kept');
    assert.equal(compiledBy(() => { for (let i = 0; i < 3; i++) db.prepare('PRAGMA user_version').get(); }), 3);
    // A setting that changes what a statement does reaches the statements that are kept: SQLite compiles them anew.
    db.exec('CREATE TABLE parent(id INTEGER PRIMARY KEY); CREATE TABLE child(id INTEGER PRIMARY KEY, parent INTEGER REFERENCES parent(id))');
    const child = parent => db.prepare('INSERT INTO child(parent) VALUES(?)').run(parent).changes;
    assert.throws(() => child(7), /FOREIGN KEY constraint failed/);
    db.exec('PRAGMA foreign_keys=OFF'); assert.equal(child(7), 1);
    db.exec('PRAGMA foreign_keys=ON'); assert.throws(() => child(8), /FOREIGN KEY constraint failed/);
    db.prepare('PRAGMA foreign_keys=OFF').run(); assert.equal(child(8), 1);
    db.prepare('PRAGMA foreign_keys=ON').run(); assert.throws(() => child(9), /FOREIGN KEY constraint failed/);
    db.exec('DELETE FROM child'); assert.equal(db.statements.kept, 1);
    // Transactions through statements go on as before.
    for (const [end, rows] of [['COMMIT', 1], ['ROLLBACK', 1], ['COMMIT', 2]]) {
      db.prepare('BEGIN IMMEDIATE').run(); assert.equal(db.isTransaction, true);
      db.prepare('INSERT INTO t(b) VALUES(?)').run('row' + rows + end);
      db.prepare(end).run(); assert.equal(db.isTransaction, false);
      assert.equal(db.prepare('SELECT count(*) n FROM t').get().n, rows);
    }
    // The records file is attached by a statement with the path as its value (records.mjs).
    for (let round = 0; round < 3; round++) {
      db.prepare('ATTACH DATABASE ? AS records').run(f.records);
      db.exec('CREATE TABLE IF NOT EXISTS records.r(a INTEGER PRIMARY KEY, b TEXT)');
      db.prepare('INSERT INTO records.r(b) VALUES(?)').run('round' + round);
      assert.equal(db.prepare('SELECT count(*) n FROM records.r').get().n, round + 1);
      // Statements on the attached file are kept and at rest: they do not hold the file.
      db.exec('DETACH DATABASE records');
      assert.throws(() => db.prepare('SELECT count(*) n FROM records.r').get(), /no such table: records\.r/, 'a kept statement of a file that is gone fails as a new one would');
    }
    assert.match(String(Object.values(db.prepare('EXPLAIN QUERY PLAN SELECT a FROM t WHERE a=1').get()).join(' ')), /SEARCH/);
  } finally { db.close(); }
});

test('A kept statement sees a schema that changed after it was compiled', () => {
  const db = memory();
  try {
    db.prepare('INSERT INTO t(b) VALUES(?)').run('one');
    const all = () => ({ ...db.prepare('SELECT * FROM t WHERE a=1').get() });
    const column = name => !!db.prepare("SELECT 1 FROM pragma_table_info('t') WHERE name=?").get(name);
    assert.deepEqual(all(), { a: 1, b: 'one' }); assert.equal(column('c'), false);
    db.exec("ALTER TABLE t ADD COLUMN c TEXT NOT NULL DEFAULT 'new'");
    assert.deepEqual(all(), { a: 1, b: 'one', c: 'new' }); assert.equal(column('c'), true);
    db.exec('ALTER TABLE t DROP COLUMN c');
    assert.deepEqual(all(), { a: 1, b: 'one' }); assert.equal(column('c'), false);
    // A table made anew under the same name (the way a migration changes a CHECK): the kept statements read the new one.
    db.exec('CREATE TABLE t_next(a INTEGER PRIMARY KEY, b TEXT UNIQUE, d INTEGER DEFAULT 7); INSERT INTO t_next(a,b) SELECT a,b FROM t; DROP TABLE t; ALTER TABLE t_next RENAME TO t;');
    assert.deepEqual(all(), { a: 1, b: 'one', d: 7 });
    // A statement of a table that is gone fails when it is run, and runs again once the table is back.
    db.exec('CREATE TABLE gone(a)'); db.prepare('INSERT INTO gone VALUES(1)').run();
    assert.equal(db.prepare('SELECT count(*) n FROM gone').get().n, 1);
    db.exec('DROP TABLE gone');
    assert.throws(() => db.prepare('SELECT count(*) n FROM gone').get(), /no such table: gone/);
    db.exec('CREATE TABLE gone(a)');
    assert.equal(db.prepare('SELECT count(*) n FROM gone').get().n, 0);
    // Inside a transaction that is rolled back, too.
    db.exec('BEGIN'); db.exec('ALTER TABLE t ADD COLUMN e INTEGER DEFAULT 5'); assert.equal(all().e, 5); db.exec('ROLLBACK');
    assert.deepEqual(all(), { a: 1, b: 'one', d: 7 });
  } finally { db.close(); }
});

test('A statement that failed is used again: a broken rule, a busy database, a transaction rolled back', async t => {
  const f = await folder(t), db = new ReusingDatabase(f.path), other = new DatabaseSync(f.path);
  try {
    db.exec('PRAGMA journal_mode=WAL; PRAGMA busy_timeout=0; CREATE TABLE t(a INTEGER PRIMARY KEY, b TEXT UNIQUE)');
    const insert = value => db.prepare('INSERT INTO t(b) VALUES(?)').run(value), count = () => db.prepare('SELECT count(*) n FROM t').get().n;
    insert('one');
    assert.throws(() => insert('one'), /UNIQUE constraint failed/);
    assert.equal(insert('two').changes, 1);
    assert.throws(() => db.prepare('INSERT INTO t(b) VALUES(?)').run('a', 'b'), /column index out of range/);
    assert.equal(insert('three').changes, 1);
    // Another connection holds the write lock: the statement fails at once, and runs when the lock is gone.
    other.exec('BEGIN IMMEDIATE');
    assert.throws(() => insert('four'), /database is locked/);
    assert.throws(() => insert('four'), /database is locked/);
    assert.equal(count(), 3, 'reading goes on meanwhile');
    other.exec('COMMIT');
    assert.equal(insert('four').changes, 1);
    // A failure inside a transaction: the statements before and after it are the same kept ones.
    assert.equal(compiledBy(() => {
      db.exec('BEGIN IMMEDIATE'); insert('five'); assert.throws(() => insert('five'), /UNIQUE/); insert('six'); db.exec('ROLLBACK');
      db.exec('BEGIN IMMEDIATE'); insert('five'); db.exec('COMMIT');
    }), 0);
    assert.equal(count(), 5); assert.equal(db.isTransaction, false);
    // A statement that failed holds nothing afterwards: the log can be carried over whole and the file cleaned.
    assert.throws(() => insert('five'), /UNIQUE/);
    assert.equal(db.prepare('PRAGMA wal_checkpoint(TRUNCATE)').get().busy, 0);
    db.exec('VACUUM');
    // A text that does not compile is not kept: it fails the same way each time, and compiles once the table is there.
    for (let i = 0; i < 2; i++) assert.throws(() => db.prepare('SELECT a FROM later'), /no such table: later/);
    assert.throws(() => db.prepare('SELEC 1'), /syntax error/);
    assert.throws(() => db.prepare(5), { code: 'ERR_INVALID_ARG_TYPE' });
    db.exec('CREATE TABLE later(a)'); assert.equal(db.prepare('SELECT a FROM later').get(), undefined);
  } finally { other.close(); db.close(); }
});

test('The Store keeps its transactions: what fails is rolled back with statements that are used again', () => {
  const store = new Store(':memory:');
  try {
    store.addUser({ name: 'alice', passwordHash: 'fixture' });
    assert.throws(() => store.addUser({ name: 'alice', passwordHash: 'fixture' }), /UNIQUE constraint failed/);
    assert.equal(store.db.isTransaction, false);
    assert.equal(store.db.prepare('SELECT count(*) n FROM users').get().n, 1);
    assert.equal(store.db.prepare("SELECT count(*) n FROM audit_events WHERE event='user_created'").get().n, 1, 'the record of the account that was refused went with it');
    assert.throws(() => store.transaction(() => { store.audit('fixture', 'test', 'one'); throw Error('stop'); }), /stop/);
    assert.equal(store.db.prepare("SELECT count(*) n FROM audit_events WHERE event='fixture'").get().n, 0);
    store.transaction(() => { store.audit('fixture', 'test', 'two'); store.transaction(() => store.audit('fixture', 'test', 'three')); });
    assert.equal(store.db.prepare("SELECT count(*) n FROM audit_events WHERE event='fixture'").get().n, 2);
    store.addUser({ name: 'bob', passwordHash: 'fixture' });
    assert.deepEqual(store.db.prepare('SELECT username FROM users ORDER BY username').all().map(row => row.username), ['alice', 'bob']);
  } finally { store.close(); }
});

test('After close no file is held: the database and the records can be renamed and deleted at once', async t => {
  const f = await folder(t), store = new Store(f.path, { records: f.records });
  const { alice, hosts } = filled(store);
  for (let i = 0; i < 20; i++) receiveClientDiagnostics(store, alice, batch());
  recordHostEventHistory(store, hosts[0].id, hostReport([1, 2, 3]));
  clientDiagnostics(store, null); store.listDesktops(alice.id);
  // Statements that are still referenced when the store closes, one of them in the middle of its rows.
  const held = [store.db.prepare('SELECT count(*) n FROM records.client_diagnostics'), store.db.prepare('SELECT * FROM users'), store.db.prepare('INSERT INTO settings(key,value) VALUES(?,?)')];
  const rows = store.db.prepare('SELECT id FROM records.client_diagnostics ORDER BY id').iterate(); rows.next();
  assert.equal(held[0].get().n, 20);
  assert.ok(store.db.statements.kept > 20, `${store.db.statements.kept} statements kept`);
  store.close();
  assert.equal(store.db.statements.kept, 0);
  assert.throws(() => held[0].get(), /statement has been finalized/);
  assert.throws(() => rows.next(), /statement has been finalized/); assert.equal(rows.next().done, true);
  assert.throws(() => store.db.prepare('SELECT 1'), /database is not open/);
  assert.throws(() => store.db.close(), /database is not open/);
  // On Windows a file that is still open can be neither renamed nor deleted.
  for (const name of readdirSync(f.directory)) { renameSync(join(f.directory, name), join(f.directory, 'moved-' + name)); unlinkSync(join(f.directory, 'moved-' + name)); }
  assert.deepEqual(readdirSync(f.directory), []);
  rmSync(f.directory, { recursive: true }); assert.equal(existsSync(f.directory), false);
  // The same connection opened again starts without the statements of the one before.
  const db = new ReusingDatabase(':memory:'); db.exec('CREATE TABLE t(a)'); db.prepare('SELECT a FROM t').get(); db.close();
  db.open(); db.exec('CREATE TABLE t(a, b)'); assert.equal(db.prepare('SELECT a FROM t').get(), undefined); assert.equal(db.statements.kept, 1);
  db[Symbol.dispose](); assert.equal(db.statements.kept, 0); assert.equal(db.isOpen, false);
});

test('A store that fails while it starts closes its connection and leaves the file free', async t => {
  const f = await folder(t);
  const newer = new DatabaseSync(f.path); newer.exec('PRAGMA user_version=21'); newer.close();
  assert.throws(() => new Store(f.path), /database_version_too_new/);
  renameSync(f.path, f.path + '.moved'); unlinkSync(f.path + '.moved');
});

test('Kept statements stand in the way of no copy, no cleaning and no second connection', async t => {
  const f = await folder(t), store = new Store(f.path, { records: f.records });
  try {
    const { alice } = filled(store);
    // No thread of its own for the log of the records here: its connection would be a third one, at times of its own.
    store.recordsSettleOwn = true;
    for (let i = 0; i < 10; i++) receiveClientDiagnostics(store, alice, batch());
    store.listDesktops(alice.id); clientDiagnostics(store, 'pve-149');
    assert.ok(store.db.statements.kept > 20);
    // The snapshot a backup starts from (backup-database.mjs snapshotDatabase), while the statements are kept.
    const copy = join(f.directory, 'copy.sqlite');
    await backup(store.db, copy);
    const read = new DatabaseSync(copy, { readOnly: true });
    try { assert.equal(read.prepare('SELECT count(*) n FROM users').get().n, 2); } finally { read.close(); }
    unlinkSync(copy);
    store.db.exec('VACUUM');
    assert.equal(store.db.prepare('PRAGMA wal_checkpoint(TRUNCATE)').get().busy, 0);
    assert.equal(store.db.prepare('PRAGMA records.wal_checkpoint(TRUNCATE)').get().busy, 0);
    // A second connection writes both files while the first keeps its statements, and the first reads what it wrote.
    const second = new DatabaseSync(f.path); second.exec('PRAGMA busy_timeout=0');
    try { second.prepare("INSERT INTO settings(key,value) VALUES('second','wrote')").run(); } finally { second.close(); }
    const records = new DatabaseSync(f.records); records.exec('PRAGMA busy_timeout=0');
    try { records.exec('DELETE FROM client_diagnostics WHERE id=(SELECT min(id) FROM client_diagnostics)'); } finally { records.close(); }
    assert.equal(store.setting('second'), 'wrote'); assert.equal(clientDiagnosticCount(store, alice.id), 9);
    // The records file leaves the connection and comes back (records.mjs detaches it when it cannot be set up).
    store.db.exec('DETACH DATABASE records');
    assert.throws(() => clientDiagnosticCount(store, alice.id), /no such table/);
    store.db.prepare('ATTACH DATABASE ? AS records').run(f.records);
    assert.equal(clientDiagnosticCount(store, alice.id), 9);
    receiveClientDiagnostics(store, alice, batch()); assert.equal(clientDiagnosticCount(store, alice.id), 10);
  } finally { store.close(); }
});

test('The statements kept are bounded: the one unused for longest goes, however many texts are built', () => {
  const db = memory();
  try {
    const text = i => `SELECT a FROM t WHERE a IN (${Array.from({ length: i + 1 }, () => '?').join(',')})`;
    assert.equal(compiledBy(() => { for (let i = 0; i < statementLimit; i++) db.prepare(text(i)).get(...Array(i + 1).fill(1)); }), statementLimit);
    assert.equal(db.statements.kept, statementLimit);
    assert.equal(compiledBy(() => { for (let i = 0; i < statementLimit; i++) db.prepare(text(i)); }), 0, 'all of them are kept');
    // The first is used again, then 40 new texts come: the first stays, the 40 used longest ago go.
    db.prepare(text(0)).get(1);
    for (let i = 0; i < 40; i++) db.prepare(`SELECT ${i} n, a FROM t`).all();
    assert.equal(db.statements.kept, statementLimit);
    assert.equal(compiledBy(() => { db.prepare(text(0)); for (let i = 41; i < statementLimit; i++) db.prepare(text(i)); for (let i = 0; i < 40; i++) db.prepare(`SELECT ${i} n, a FROM t`); }), 0);
    assert.equal(compiledBy(() => db.prepare(text(1))), 1, 'the one unused for longest was let go');
    // Ten thousand texts that differ: the store holds no more than its bound, and a held object goes on working.
    const held = db.prepare('SELECT count(*) n FROM t');
    for (let i = 0; i < 10000; i++) db.prepare(`SELECT ${i} n`).get();
    assert.equal(db.statements.kept, statementLimit);
    assert.equal(held.get().n, 0);
    assert.equal(db.prepare('SELECT 9999 n').get().n, 9999);
  } finally { db.close(); }
});

test('A test that puts its own prepare on a store finds the reusing one again when it takes it off', () => {
  // records.test.mjs and retention.test.mjs read the statements of a call this way.
  const store = new Store(':memory:');
  try {
    assert.equal(store.db instanceof ReusingDatabase, true); assert.equal(store.db instanceof DatabaseSync, true);
    const prepare = store.db.prepare.bind(store.db), texts = [];
    store.db.prepare = sql => { texts.push(sql); return prepare(sql); };
    store.setting('one'); store.setting('two');
    delete store.db.prepare;
    assert.deepEqual(texts, ['SELECT value FROM settings WHERE key=?', 'SELECT value FROM settings WHERE key=?'], 'every use is seen, compiled or not');
    assert.equal(compiledBy(() => store.setting('three')), 0);
  } finally { store.close(); }
});
