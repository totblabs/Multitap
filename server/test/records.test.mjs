// records-file-v1, records-room-v1 (src/records.mjs): what the apps report and each Host's events are kept
// in a file of their own, for 30 days.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, rm, readdir, writeFile, mkdir, readFile } from 'node:fs/promises';
import { existsSync, readFileSync, renameSync, statSync, writeFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import { Store } from '../src/store.mjs';
import { limitsOf, memoryRecordLimits, recordLimits, recordsFileName, recordStep, recordsFull, recordsRoomBytes, recordsRoomCheckMs, recordsRoomSaidMs, recordsCarried, recordsSettle, recordsSettleEvery } from '../src/records.mjs';
import { safeClientDiagnosticReport, receiveClientDiagnostics, clientDiagnostics, clientDiagnosticCount, clientDiagnosticEvidence, expireClientDiagnostics } from '../src/client-diagnostics.mjs';
import { recordHostEventHistory, hostEventHistory, hostEventCount, safeDiagnosticReport } from '../src/host-diagnostics.mjs';
import { streamStatsSessions } from '../src/admin-monitoring.mjs';
import { snapshotDatabase } from '../src/backup-database.mjs';
import { pruneStep, RetentionSweeper, clientDiagnosticBatch } from '../src/retention.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

const DAY = 86400000, operationId = '614c03e4-5595-4d77-a075-f6a61cfc4e8b';
let sequence = 0;
function batch(kind, desktopId = 'pve-149', time = Date.now()) {
  const at = new Date(time).toISOString(), events = {
    stats: [{ time: at, event: 'streamStats', desktopId, mode: 'stream', sessionId: operationId, values: { samples: 30, decodeFps10: 598 } }],
    inventory: [{ time: at, event: 'inventory', values: { ok: true } }],
    failure: [{ time: at, event: 'displayConfigure', desktopId, operationId, mode: 'stream', code: 'display_configuration_failed', values: { ok: false } }],
    both: [{ time: at, event: 'streamStats', desktopId, values: { samples: 1 } }, { time: at, event: 'streamEnd', desktopId: 'pve-170', values: {} }],
  }[kind];
  return { protocol: 'client-diagnostics-v1', runId: 'c'.repeat(32), sequence: ++sequence, version: '1.1.111', events };
}
function accounts(store) {
  for (const name of ['alice', 'bob', 'carol']) store.addUser({ name, passwordHash: 'fixture' });
  store.syncProxmox([{ vmid: 1490, node: 'n', name: 'A', status: 'running' }, { vmid: 149, node: 'n', name: 'B', status: 'running' }, { vmid: 170, node: 'n', name: 'C', status: 'running' }], 'fixture');
  for (const name of ['alice', 'bob', 'carol']) for (const vm of ['pve-1490', 'pve-149', 'pve-170']) store.assign(name, vm);
  return store;
}
const started = Date.now(), at = ms => new Date(started + ms).toISOString();
const event = (ms, values = { action: 250, stage: 31, ok: true, items: ms }) => ({ time: at(ms), event: 'hostAction', values });
const hostReport = events => safeDiagnosticReport({ protocol: 'host-diagnostics-v1', source: 'host-service', version: '1.1.112', collectedAt: at(0), interactiveSession: true, consoleSession: true, captureAvailable: true,
  display: { observed: true, observationAgeMs: 0, installed: true, deviceReady: true, owned: true, activeDisplay: true, configurationPending: false, recoveryRequired: false, rebootRequired: false, remoteSession: false, monitorCount: 0, width: 0, height: 0, reason: '' },
  native: { available: false }, events });
function enrolled(store, vmids) {
  return vmids.map((vmid, index) => {
    const code = newToken(), machine = `00000000-1234-1234-1234-00000000000${index}`;
    store.issueEnrollment('pve-' + vmid, machine, tokenHash(code), 'fixture');
    store.consumeEnrollment(tokenHash(code), machine, { hostname: 'fixture', version: '1.1.112', tokenHash: tokenHash(newToken()) });
    return store.db.prepare('SELECT id FROM hosts WHERE desktop_id=?').get('pve-' + vmid).id;
  });
}
async function folder(t) {
  const directory = await mkdtemp(join(tmpdir(), 'multitap-records-'));
  t.after(() => rm(directory, { recursive: true, force: true }));
  return { directory, path: join(directory, 'broker.sqlite'), records: join(directory, recordsFileName) };
}
const count = (store, table) => store.db.prepare(`SELECT count(*) n FROM ${table}`).get().n;
const audits = (store, name) => store.db.prepare('SELECT actor,subject FROM audit_events WHERE event=?').all(name);

test('The limits: 30 days, and room for a month of the busiest account and Host', () => {
  // Stated here so that none changes by accident. What they were measured from is in src/records.mjs.
  assert.deepEqual({ ...recordLimits }, { days: 30, clientPerUser: 131072, clientTotal: 524288, clientNewest: 384, hostEvents: 65536, hostShown: 500 });
  assert.equal(recordsFileName, 'records.sqlite');
  assert.ok(Object.isFrozen(recordLimits));
});

test('The broker keeps the records in a file of their own, and broker.sqlite stays as a broker before 1.2.126 knows it', async t => {
  const f = await folder(t);
  let store = accounts(new Store(f.path, { records: f.records }));
  const [host] = enrolled(store, [149]), now = Date.now();
  receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now);
  recordHostEventHistory(store, host, hostReport([event(1), event(2)]), now);
  assert.equal(count(store, 'records.client_diagnostics'), 1); assert.equal(count(store, 'records.host_diagnostic_events'), 2);
  assert.equal(count(store, 'main.client_diagnostics'), 0); assert.equal(count(store, 'main.host_diagnostic_events'), 0);
  assert.deepEqual(store.db.prepare('PRAGMA records.journal_mode').get().journal_mode, 'wal');
  assert.equal(store.db.prepare('PRAGMA records.synchronous').get().synchronous, 1, 'a commit of these rows does not wait for the disk');
  store.close();
  assert.ok((await readdir(f.directory)).includes(recordsFileName));
  const file = new DatabaseSync(f.records, { readOnly: true });
  try {
    assert.equal(file.prepare('SELECT count(*) n FROM client_diagnostics').get().n, 1);
    assert.equal(file.prepare('SELECT count(*) n FROM host_diagnostic_events').get().n, 2);
  } finally { file.close(); }
  // The server's own database: the two tables are there, empty, and its version is the one of 1.2.125.
  const main = new DatabaseSync(f.path, { readOnly: true });
  try {
    assert.equal(main.prepare('PRAGMA user_version').get().user_version, 19);
    assert.deepEqual(main.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name IN ('client_diagnostics','host_diagnostic_events') ORDER BY name").all().map(row => row.name), ['client_diagnostics', 'host_diagnostic_events']);
    assert.ok(main.prepare("SELECT 1 FROM pragma_table_info('client_diagnostics') WHERE name='evidence'").get());
    assert.equal(main.prepare('SELECT count(*) n FROM client_diagnostics').get().n, 0);
    assert.equal(main.prepare("SELECT count(*) n FROM sqlite_master WHERE name LIKE '%diagnostic_counts' OR name LIKE '%diagnostic_desktops'").get().n, 0, 'nothing new in broker.sqlite');
  } finally { main.close(); }
  // Any store but the broker's own (a command, the backup helper, a test) has empty records in memory.
  store = new Store(f.path);
  try {
    assert.equal(store.recordsPath, ':memory:');
    assert.equal(store.db.prepare('PRAGMA database_list').all().find(row => row.name === 'records').file, '');
    assert.equal(count(store, 'records.client_diagnostics'), 0);
  } finally { store.close(); }
  store = new Store(f.path, { records: f.records });
  try {
    assert.equal(clientDiagnostics(store, 'pve-149').events.length, 1, 'read again after a restart');
    assert.equal(hostEventHistory(store, host).length, 2);
  } finally { store.close(); }
});

test('Rows a broker before 1.2.126 wrote are moved at the start, in their order, and again after an update that went back', async t => {
  const f = await folder(t), now = Date.now();
  // The data as 1.2.125 left it: the rows are in broker.sqlite.
  let store = accounts(new Store(f.path));
  const alice = store.findUser('alice').id, [host] = enrolled(store, [149]);
  const reports = ['stats', 'failure', 'inventory', 'both'].map((kind, index) => safeClientDiagnosticReport(batch(kind, index === 0 ? 'pve-1490' : 'pve-149')));
  const old = store.db.prepare('INSERT INTO client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?)');
  reports.forEach((report, index) => old.run(alice, now + index, report.runId, report.sequence, JSON.stringify(report), clientDiagnosticEvidence(report)));
  const oldEvent = store.db.prepare('INSERT INTO host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?)');
  for (let i = 0; i < 3; i++) oldEvent.run(host, now + i, '1.1.112', JSON.stringify(event(i)));
  assert.equal(count(store, 'records.client_diagnostics'), 0, 'a store that is not the broker moves nothing');
  store.close();
  // 1.2.126 starts.
  store = new Store(f.path, { records: f.records });
  assert.equal(count(store, 'main.client_diagnostics'), 0); assert.equal(count(store, 'main.host_diagnostic_events'), 0);
  assert.deepEqual(store.db.prepare('SELECT user_id,received_at,sequence,evidence FROM records.client_diagnostics ORDER BY id').all().map(row => ({ ...row })),
    reports.map((report, index) => ({ user_id: alice, received_at: now + index, sequence: report.sequence, evidence: clientDiagnosticEvidence(report) })));
  assert.equal(clientDiagnosticCount(store, alice), 4); assert.equal(clientDiagnosticCount(store), 4); assert.equal(hostEventCount(store, host), 3);
  // What was moved is found by its desktop like anything stored here.
  assert.deepEqual(clientDiagnostics(store, 'pve-1490', now + 10).events.map(row => row.event), ['streamStats']);
  assert.deepEqual(clientDiagnostics(store, 'pve-170', now + 10).events.map(row => row.event), ['streamEnd']);
  assert.equal(hostEventHistory(store, host, now + 10).length, 3);
  receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now + 20);
  store.close();
  // The update went back: 1.2.125 runs on the same data for a while and writes into broker.sqlite again,
  // with its own statements. One batch is a repeat of one that was moved.
  const previous = new DatabaseSync(f.path);
  const again = safeClientDiagnosticReport(batch('failure')), repeat = reports[1];
  previous.prepare('INSERT INTO client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?) ON CONFLICT(user_id,run_id,sequence) DO NOTHING').run(alice, now + 30, again.runId, again.sequence, JSON.stringify(again), 1);
  previous.prepare('INSERT INTO client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?) ON CONFLICT(user_id,run_id,sequence) DO NOTHING').run(alice, now + 31, repeat.runId, repeat.sequence, JSON.stringify(repeat), 1);
  previous.prepare('INSERT INTO host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?) ON CONFLICT(host_id,row) DO NOTHING').run(host, now + 30, '1.1.112', JSON.stringify(event(2)));
  previous.prepare('INSERT INTO host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?) ON CONFLICT(host_id,row) DO NOTHING').run(host, now + 31, '1.1.112', JSON.stringify(event(7)));
  previous.prepare('DELETE FROM client_diagnostics WHERE received_at<?').run(now - 7 * DAY);
  previous.close();
  store = new Store(f.path, { records: f.records });
  try {
    assert.equal(count(store, 'main.client_diagnostics'), 0); assert.equal(count(store, 'main.host_diagnostic_events'), 0);
    assert.equal(count(store, 'records.client_diagnostics'), 6, 'four, one, and the one of the time between; the repeat once');
    assert.equal(clientDiagnosticCount(store, alice), 6);
    assert.equal(store.db.prepare('SELECT sequence FROM records.client_diagnostics ORDER BY id DESC LIMIT 1').get().sequence, again.sequence, 'behind what was here');
    assert.equal(count(store, 'records.host_diagnostic_events'), 4); assert.equal(hostEventCount(store, host), 4);
  } finally { store.close(); }
});

test('A records file that is no database is put aside and the server starts with a new one', async t => {
  const f = await folder(t);
  accounts(new Store(f.path, { records: f.records })).close();
  for (const suffix of ['-wal', '-shm']) await rm(f.records + suffix, { force: true });
  await writeFile(f.records, Buffer.alloc(8192, 0x5a));
  const store = new Store(f.path, { records: f.records });
  try {
    assert.equal(store.recordsPath, f.records);
    const names = await readdir(f.directory);
    assert.equal(names.filter(name => /^records\.sqlite\.damaged-\d+$/.test(name)).length, 1, names.join(' '));
    assert.equal((await readFile(join(f.directory, names.find(name => name.includes('.damaged-'))))).length, 8192, 'the file as it was');
    assert.equal(audits(store, 'records_file_replaced').length, 1);
    receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'));
    assert.equal(clientDiagnostics(store).events.length, 1);
  } finally { store.close(); }
});

test('When the records file cannot be opened the server starts all the same, with the records in memory', async t => {
  const f = await folder(t);
  await mkdir(f.records); // a folder where the file should be
  const store = accounts(new Store(f.path, { records: f.records }));
  try {
    assert.equal(store.recordsPath, ':memory:');
    assert.equal(audits(store, 'records_file_unavailable').length, 1);
    assert.equal(audits(store, 'records_file_replaced').length, 0);
    // In memory a month of records would be more than the container may use: as few as 1.2.125 kept.
    assert.deepEqual(memoryRecordLimits, { clientPerUser: 1024, clientTotal: 4096, hostEvents: 500 });
    assert.deepEqual(limitsOf(store), { ...recordLimits, ...memoryRecordLimits });
    receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'));
    assert.equal(clientDiagnostics(store).events.length, 1);
    assert.equal(recordsFull(store), false);
  } finally { store.close(); }
});

test('How many an account and a Host have is kept right through every insert and delete, and made anew at a start that finds them wrong', async t => {
  const f = await folder(t);
  let store = accounts(new Store(f.path, { records: f.records }));
  const users = ['alice', 'bob', 'carol'].map(name => store.findUser(name)), [hostA, hostB] = enrolled(store, [149, 170]), now = Date.now();
  const check = () => {
    for (const user of users) assert.equal(clientDiagnosticCount(store, user.id), store.db.prepare('SELECT count(*) n FROM records.client_diagnostics WHERE user_id=?').get(user.id).n, user.username);
    assert.equal(clientDiagnosticCount(store), count(store, 'records.client_diagnostics'));
    for (const host of [hostA, hostB]) assert.equal(hostEventCount(store, host), store.db.prepare('SELECT count(*) n FROM records.host_diagnostic_events WHERE host_id=?').get(host).n);
    assert.equal(count(store, 'records.client_diagnostic_desktops'), store.db.prepare("SELECT count(*) n FROM (SELECT DISTINCT d.id,json_extract(e.value,'$.desktopId') FROM records.client_diagnostics d, json_each(d.report,'$.events') e WHERE json_type(e.value,'$.desktopId')='text')").get().n, 'one row for each desktop a batch is about');
  };
  for (let i = 0; i < 90; i++) {
    const report = batch(['stats', 'failure', 'inventory', 'both'][i % 4]);
    receiveClientDiagnostics(store, users[i % 3], report, now + i);
    if (i % 5 === 0) receiveClientDiagnostics(store, users[i % 3], report, now + i); // the same batch again: stored once
    recordHostEventHistory(store, i % 2 ? hostA : hostB, hostReport([event(i), event(i - 1)]), now + i);
  }
  check();
  assert.equal(clientDiagnosticCount(store), 90);
  store.db.prepare('DELETE FROM records.client_diagnostics WHERE id%3=0').run();
  store.db.prepare('DELETE FROM records.host_diagnostic_events WHERE id%4=0').run();
  check();
  store.db.prepare('DELETE FROM records.client_diagnostics WHERE user_id=?').run(users[2].id);
  check();
  assert.equal(store.db.prepare('SELECT 1 FROM records.client_diagnostic_counts WHERE user_id=?').get(users[2].id), undefined, 'no count of nothing is left');
  // A count that went wrong does not stay wrong.
  store.db.exec('UPDATE records.client_diagnostic_counts SET batches=batches+1000; UPDATE records.host_diagnostic_event_counts SET events=1;');
  store.close();
  store = new Store(f.path, { records: f.records });
  try { check(); } finally { store.close(); }
});

test('No read and no upload sorts the records, searches their text or counts their rows', () => {
  const store = accounts(new Store(':memory:')), users = ['alice', 'bob', 'carol'].map(name => store.findUser(name)), [host] = enrolled(store, [149]), now = Date.now();
  store.recordLimits = { clientPerUser: 40, clientTotal: 100, clientNewest: 8, hostEvents: 30 };
  try {
    for (let i = 0; i < 150; i++) receiveClientDiagnostics(store, users[i % 3], batch(i % 4 ? 'stats' : 'failure', ['pve-149', 'pve-170'][i % 2]), now + i);
    for (let i = 0; i < 12; i++) recordHostEventHistory(store, host, hostReport(Array.from({ length: 4 }, (_, n) => event(i * 4 + n))), now + i);
    assert.equal(clientDiagnosticCount(store), 100); assert.equal(hostEventCount(store, host), 30);
    const prepare = store.db.prepare.bind(store.db), statements = new Set();
    store.db.prepare = sql => { statements.add(sql); return prepare(sql); };
    receiveClientDiagnostics(store, users[0], batch('stats'), now + 200);
    recordHostEventHistory(store, host, hostReport([event(900)]), now + 200);
    clientDiagnostics(store, null, now + 200); clientDiagnostics(store, 'pve-149', now + 200);
    hostEventHistory(store, host, now + 200); streamStatsSessions(store, now + 200);
    while (pruneStep(store, now + 200));
    delete store.db.prepare;
    const mine = [...statements].filter(sql => sql.includes('records.'));
    assert.ok(mine.length >= 12, `${mine.length} statements`);
    for (const sql of mine) {
      assert.equal(/instr\(|json_each|count\(\*\)/.test(sql), false, sql);
      const plan = store.db.prepare('EXPLAIN QUERY PLAN ' + sql).all().map(row => row.detail);
      assert.equal(plan.some(step => /TEMP B-TREE|MATERIALIZE|AUTOMATIC/.test(step)), false, `${sql}\n${plan.join('\n')}`);
      // A table of records is read through an index. Read as it lies it is only from its newest end, to stop
      // after what is shown (`d`) or at the one row asked for; the rows to go are taken from the index of their
      // kind, oldest first, up to a limit. The small tables of counts may be read whole.
      for (const step of plan) {
        if (!/^SCAN/.test(step)) continue;
        const known = step === 'SCAN d' && /ORDER BY d\.id DESC/.test(sql)
          || step === 'SCAN records.client_diagnostics' && /ORDER BY id DESC LIMIT 1 OFFSET \d+$/.test(sql)
          || /USING COVERING INDEX client_diagnostics_evidence$/.test(step) && /ORDER BY evidence,id LIMIT \?\)$/.test(sql)
          || /^SCAN c$|client_diagnostic_counts|host_diagnostic_event_counts/.test(step);
        assert.ok(known, `${sql}\n${plan.join('\n')}`);
      }
    }
  } finally { store.close(); }
});

test('The records of an account or a Host that is gone are never shown, and the sweep removes them a few at a time', () => {
  const store = accounts(new Store(':memory:')), [alice, bob] = ['alice', 'bob'].map(name => store.findUser(name)), [hostA, hostB, hostC] = enrolled(store, [149, 170, 1490]), now = Date.now();
  store.addUser({ name: 'owner', passwordHash: 'fixture', role: 'admin' });
  try {
    for (let i = 0; i < 100; i++) receiveClientDiagnostics(store, i % 2 ? alice : bob, batch('failure'), now);
    for (const host of [hostA, hostB, hostC]) recordHostEventHistory(store, host, hostReport([event(1), event(2)]), now);
    store.deleteUser('bob', store.findUser('owner').id, bob.id);
    assert.equal(count(store, 'records.client_diagnostics'), 100, 'deleting an account does not wait for a long delete');
    assert.ok(clientDiagnostics(store, null, now).events.every(row => row.account === 'alice'));
    assert.equal(streamStatsSessions(store, now).sessions.length, 0);
    store.db.prepare('UPDATE hosts SET revoked=1 WHERE id=?').run(hostB);
    store.db.prepare('DELETE FROM host_diagnostics WHERE host_id=?').run(hostC); store.db.prepare('DELETE FROM hosts WHERE id=?').run(hostC);
    assert.equal(pruneStep(store, now), true);
    assert.equal(count(store, 'records.client_diagnostics'), 100 - 32, 'one step, one small batch');
    while (pruneStep(store, now));
    assert.equal(count(store, 'records.client_diagnostics'), 50);
    assert.equal(clientDiagnosticCount(store, bob.id), 0); assert.equal(clientDiagnosticCount(store, alice.id), 50);
    assert.deepEqual(store.db.prepare('SELECT DISTINCT host_id FROM records.host_diagnostic_events').all().map(row => row.host_id), [hostA]);
    assert.equal(hostEventHistory(store, hostA, now).length, 2);
  } finally { store.close(); }
});

test('records-room-v1: on a disk that is nearly full the records stop growing, and it is said once a day at most', () => {
  const store = accounts(new Store(':memory:')), alice = store.findUser('alice'), [host] = enrolled(store, [149]);
  store.recordLimits = { clientNewest: 4, hostShown: 6 };
  let free = recordsRoomBytes * 4, asked = 0, now = Date.now();
  store.recordsFree = () => { asked++; return free; };
  try {
    for (let i = 0; i < 10; i++) receiveClientDiagnostics(store, alice, batch(i % 2 ? 'stats' : 'failure'), now);
    for (let i = 0; i < 5; i++) recordHostEventHistory(store, host, hostReport([event(i * 2), event(i * 2 + 1)]), now);
    assert.equal(clientDiagnosticCount(store), 10); assert.equal(hostEventCount(store, host), 10);
    assert.equal(asked, 1, 'the disk is asked once a minute at most');
    free = recordsRoomBytes - 1; now += recordsRoomCheckMs;
    const newest = [];
    for (let i = 0; i < 7; i++) { const report = batch('stats'); newest.push(report.sequence); receiveClientDiagnostics(store, alice, report, now + i); }
    assert.equal(clientDiagnosticCount(store), 10, 'each new batch took the place of an old one');
    assert.deepEqual(store.db.prepare('SELECT sequence FROM records.client_diagnostics ORDER BY id DESC LIMIT 4').all().map(row => row.sequence).reverse(), newest.slice(-4), 'the newest stay whatever they hold');
    assert.equal(count(store, 'records.client_diagnostics WHERE evidence=1'), 5, 'routine batches went before evidence');
    recordHostEventHistory(store, host, hostReport([event(100), event(101), event(102)]), now);
    assert.equal(hostEventCount(store, host), 10);
    assert.equal(hostEventHistory(store, host, now)[0].values.items, 102);
    assert.deepEqual(audits(store, 'records_disk_low').map(row => row.subject), [String(recordsRoomBytes)], 'said once');
    // A Host with no more than its view shows keeps what it has.
    store.db.prepare('DELETE FROM records.host_diagnostic_events WHERE id NOT IN (SELECT id FROM records.host_diagnostic_events ORDER BY id DESC LIMIT 4)').run();
    recordHostEventHistory(store, host, hostReport([event(200), event(201)]), now);
    assert.equal(hostEventCount(store, host), 6);
    // Room again: they grow again.
    free = recordsRoomBytes * 4; now += recordsRoomCheckMs;
    receiveClientDiagnostics(store, alice, batch('stats'), now);
    assert.equal(clientDiagnosticCount(store), 11);
    free = 0; now += recordsRoomCheckMs;
    receiveClientDiagnostics(store, alice, batch('stats'), now);
    assert.equal(clientDiagnosticCount(store), 11);
    assert.equal(audits(store, 'records_disk_low').length, 1, 'not again within a day, however often the room comes and goes');
    free = recordsRoomBytes * 4; now += recordsRoomSaidMs;
    receiveClientDiagnostics(store, alice, batch('stats'), now);
    free = 0; now += recordsRoomCheckMs;
    receiveClientDiagnostics(store, alice, batch('stats'), now);
    assert.equal(audits(store, 'records_disk_low').length, 2, 'a day later it is said again');
  } finally { store.close(); }
});

test('The real disk is asked for a records file, never for records in memory', async t => {
  const f = await folder(t), store = accounts(new Store(f.path, { records: f.records })), memory = new Store(':memory:');
  try {
    assert.equal(typeof recordsFull(store), 'boolean');
    assert.ok(Number.isSafeInteger(store.recordsRoomSeen.at));
    assert.equal(recordsFull(memory), false); assert.equal(memory.recordsRoomSeen, undefined);
  } finally { store.close(); memory.close(); }
});

test('A backup copies the server database without the records', async t => {
  const f = await folder(t), store = accounts(new Store(f.path, { records: f.records })), target = join(f.directory, 'snapshot.sqlite');
  try {
    for (let i = 0; i < 20; i++) receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'));
    await snapshotDatabase(store.db, target);
  } finally { store.close(); }
  const copy = new DatabaseSync(target, { readOnly: true });
  try {
    assert.equal(copy.prepare('SELECT count(*) n FROM client_diagnostics').get().n, 0);
    assert.equal(copy.prepare("SELECT count(*) n FROM sqlite_master WHERE name IN ('client_diagnostic_counts','client_diagnostic_desktops','host_diagnostic_event_counts')").get().n, 0);
    assert.equal(copy.prepare('SELECT count(*) n FROM users').get().n, 3);
  } finally { copy.close(); }
});

test('No statement of the server or of the test tools names the record tables without their file', async () => {
  const root = join(import.meta.dirname, '..'), files = (await readdir(join(root, 'src'))).filter(name => name.endsWith('.mjs')).map(name => join(root, 'src', name));
  for (const tool of ['android-device-qa/host.mjs', 'windows-desktop-qa/server.mjs']) { const path = join(root, '..', 'tools', tool); if (existsSync(path)) files.push(path); }
  // store.mjs makes and repairs the tables of the same names in broker.sqlite (a broker before 1.2.126 uses them);
  // records.mjs makes the real ones, where a statement inside `records` may not name its own file.
  const found = [];
  for (const path of files) {
    if (/[\\/](store|records)\.mjs$/.test(path)) continue;
    for (const match of (await readFile(path, 'utf8')).matchAll(/\b(?:FROM|INTO|JOIN|UPDATE|TABLE|ON)\s+(?:client_diagnostics|host_diagnostic_events|client_diagnostic_counts|client_diagnostic_desktops|host_diagnostic_event_counts)\b/g)) found.push(`${path}: ${match[0]}`);
  }
  assert.deepEqual(found, []);
  assert.ok(files.length > 100, `${files.length} files read`);
});

// Review of 1.2.126 (12-30), finding 1: the view of a desktop that only sends statistics read every batch of 30 days,
// because each of them was evidence of ANOTHER desktop of the same app (1.2 s at 20,000 batches).
test('A desktop\'s row says whether the batch holds evidence of that desktop, so its view reads no batch to find nothing in it', t => {
  const store = accounts(new Store(':memory:')), alice = store.findUser('alice'), now = Date.now();
  try {
    // One app with two desktops open: each batch is the statistics of pve-149 and something that happened on pve-170.
    receiveClientDiagnostics(store, alice, batch('failure', 'pve-149', now - 900000), now - 900000);
    for (let i = 0; i < 700; i++) receiveClientDiagnostics(store, alice, batch('both', 'pve-149', now - 800000 + i * 1000), now - 800000 + i * 1000);
    assert.deepEqual(store.db.prepare('SELECT desktop_id,evidence,count(*) n FROM records.client_diagnostic_desktops GROUP BY 1,2 ORDER BY 1,2').all().map(row => ({ ...row })),
      [{ desktop_id: 'pve-149', evidence: 0, n: 700 }, { desktop_id: 'pve-149', evidence: 1, n: 1 }, { desktop_id: 'pve-170', evidence: 1, n: 700 }]);
    assert.equal(count(store, 'records.client_diagnostics WHERE evidence=1'), 701, 'each batch as a whole is evidence, as before');
    const parse = t.mock.method(JSON, 'parse');
    const shown = clientDiagnostics(store, 'pve-149', now).events, parsed = parse.mock.callCount();
    parse.mock.restore();
    assert.equal(shown.length, 128);
    assert.equal(shown.filter(row => row.code === 'display_configuration_failed').length, 1, 'the one failure of this desktop, 700 batches back');
    assert.ok(parsed <= 2 * 128 + 2, `parsed ${parsed} of 701 batches`);
    assert.equal(clientDiagnostics(store, 'pve-170', now).events.filter(row => row.event === 'streamEnd').length, 128);
    // The rule in SQL is the rule of the code, desktop by desktop, for every kind of batch.
    for (const kind of ['stats', 'inventory', 'failure', 'both']) receiveClientDiagnostics(store, alice, batch(kind, 'pve-1490', now), now);
    for (const row of store.db.prepare('SELECT d.report,k.desktop_id,k.evidence FROM records.client_diagnostic_desktops k JOIN records.client_diagnostics d ON d.id=k.batch_id ORDER BY k.batch_id DESC LIMIT 12').all()) {
      const events = JSON.parse(row.report).events.filter(event => event.desktopId === row.desktop_id);
      assert.equal(row.evidence, clientDiagnosticEvidence({ events }), `${row.desktop_id} in ${row.report}`);
    }
    // Rows no broker writes: events that are no objects, a report that is no JSON. Neither stops the insert (and so a start that moves them).
    const raw = store.db.prepare('INSERT INTO records.client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,0)');
    const first = Number(raw.run(alice.id, now, 'r'.repeat(32), 1, '{"events":["x",7,null,[1],{"desktopId":"pve-1","event":"streamEnd"},{"desktopId":5},{"desktopId":"pve-2","event":"streamStats"}]}').lastInsertRowid);
    raw.run(alice.id, now, 'r'.repeat(32), 2, 'not json'); raw.run(alice.id, now, 'r'.repeat(32), 3, '{"events":"x"}'); raw.run(alice.id, now, 'r'.repeat(32), 4, '[1,2]');
    assert.deepEqual(store.db.prepare('SELECT desktop_id,evidence FROM records.client_diagnostic_desktops WHERE batch_id>=? ORDER BY 1').all(first).map(row => ({ ...row })), [{ desktop_id: 'pve-1', evidence: 1 }, { desktop_id: 'pve-2', evidence: 0 }]);
    assert.equal(clientDiagnosticCount(store, alice.id), 709);
  } finally { store.close(); }
});

// Finding 11: nothing said that the log is really carried over.
// It is carried over by a thread of its own (records-settle-worker.mjs), so the thread that stores the records, which
// also relays input, does not wait for the disk for it: measured with uploads 8 ms apart, 16 and 5 of 3,000 took over
// 20 ms (up to 293 ms) when the store did it itself, and none with the thread.
// The thread does not keep the process alive, so a wait for it needs something that does.
const alive = async promise => { const timer = setInterval(() => {}, 1000); try { return await promise; } finally { clearInterval(timer); } };
const settled = store => alive(new Promise(resolve => store.recordsSettler.worker.once('message', resolve)));
// What the thread says of one carry-over: no error, nobody in its way, a log with pages in it (a connection on another
// file, or on a file without a log, answers -1 and -1), and all of them in the file.
const carried = state => [state.error, state.busy, state.log > 0, state.log - state.checkpointed];
const whole = [undefined, 0, true, 0];
test('The log of the records is carried over by a thread of its own after every eighth write and after each step of the sweep; the store never does it, and records in memory have neither', async t => {
  const f = await folder(t), now = Date.now();
  for (const memory of [false, true]) {
    const store = accounts(memory ? new Store(':memory:') : new Store(f.path, { records: f.records })), alice = store.findUser('alice');
    try {
      const exec = t.mock.method(store.db, 'exec'), own = () => exec.mock.calls.filter(call => /wal_checkpoint/.test(call.arguments[0])).length;
      for (let i = 1; i <= 2 * recordsSettleEvery; i++) {
        receiveClientDiagnostics(store, alice, batch('stats'), now);
        if (memory || i < recordsSettleEvery) assert.equal(store.recordsSettler, undefined, `no thread after ${i} uploads`);
        else if (i % recordsSettleEvery === 0) { const state = await settled(store); assert.deepEqual([...carried(state), state.upTo], [...whole, i / recordsSettleEvery], `after ${i} uploads`); }
      }
      store.db.prepare('UPDATE records.client_diagnostics SET received_at=?').run(now - (recordLimits.days + 1) * DAY);
      assert.equal(pruneStep(store, now), true);
      if (!memory) { const state = await settled(store); assert.deepEqual([...carried(state), state.upTo], [...whole, 3], 'a step of the sweep asks for it at once'); }
      assert.equal(own(), 0, 'the store itself did not wait for the disk');
      assert.deepEqual(exec.mock.calls.filter(call => call.error !== undefined).map(call => String(call.error)), [], 'no statement of these failed');
      if (memory) assert.equal(store.recordsSettler, undefined);
      else assert.equal(await recordsCarried(store), true, 'nothing asked is left');
    } finally { store.close(); }
  }
});

test('Without its thread the store carries the log over itself: when it is told to, from the moment the thread has ended, and after a thread has answered with an error', async t => {
  const f = await folder(t), now = Date.now();
  let store = accounts(new Store(f.path, { records: f.records }));
  try {
    store.recordsSettleOwn = true;
    const exec = t.mock.method(store.db, 'exec'), own = () => exec.mock.calls.filter(call => /records\.wal_checkpoint\(PASSIVE\)/.test(call.arguments[0])).length;
    for (let i = 1; i <= 2 * recordsSettleEvery; i++) { receiveClientDiagnostics(store, store.findUser('alice'), batch('stats'), now); assert.equal(own(), Math.floor(i / recordsSettleEvery), `after ${i} uploads`); }
    assert.equal(store.recordsSettler, undefined, 'no thread was started');
    assert.equal(await recordsCarried(store), true, 'and nobody waits for one');
  } finally { store.close(); }
  for (const how of ['ended', 'error']) {
    store = new Store(f.path, { records: f.records });
    try {
      const alice = store.findUser('alice');
      for (let i = 0; i < recordsSettleEvery; i++) receiveClientDiagnostics(store, alice, batch('stats'), now);
      assert.deepEqual(carried(await settled(store)), whole);
      const thread = store.recordsSettler, worker = thread.worker, ended = alive(new Promise(resolve => worker.once('exit', resolve)));
      // A sweep that waits for the thread at this moment goes on.
      receiveClientDiagnostics(store, alice, batch('stats'), now); pruneStep(store, now + 40 * DAY);
      const waiting = recordsCarried(store, 30000);
      if (how === 'ended') await worker.terminate();
      else worker.emit('message', { error: 'ERR_SQLITE_ERROR', upTo: thread.asked });
      assert.equal(store.recordsSettler, null, 'the store knows that it is gone');
      await waiting; await ended;
      const exec = t.mock.method(store.db, 'exec'), own = () => exec.mock.calls.filter(call => /records\.wal_checkpoint\(PASSIVE\)/.test(call.arguments[0])).length;
      for (let i = 1; i <= recordsSettleEvery; i++) receiveClientDiagnostics(store, alice, batch('stats'), now);
      assert.ok(own() >= 1, 'the store does it itself');
      assert.equal(store.recordsSettler, null, 'and no second thread is started');
      exec.mock.restore();
    } finally { store.close(); }
  }
});

test('Closing the store ends the thread first: the log is whole in the file, the files are free at once, and a closed store starts none', async t => {
  const f = await folder(t), now = Date.now();
  // Closed while the thread may still be at its first carry-over, with a request right before the close.
  for (let round = 0; round < 6; round++) {
    const store = round ? new Store(f.path, { records: f.records }) : accounts(new Store(f.path, { records: f.records })), alice = store.findUser('alice');
    for (let i = 0; i < 3 * recordsSettleEvery; i++) receiveClientDiagnostics(store, alice, batch('stats'), now);
    if (round % 2) await settled(store);
    for (let i = 0; i < recordsSettleEvery; i++) receiveClientDiagnostics(store, alice, batch('stats'), now);
    const worker = store.recordsSettler.worker, ended = alive(new Promise(resolve => worker.once('exit', resolve)));
    const before = performance.now(); store.close(); const took = performance.now() - before;
    assert.equal(store.recordsSettler, null);
    for (const suffix of ['-wal', '-shm']) assert.equal(existsSync(f.records + suffix), false, 'the store was the last to close, so everything is in the file');
    // Windows refuses to rename a file that a thread still holds open.
    renameSync(f.records, f.records + '.moved'); renameSync(f.records + '.moved', f.records);
    assert.ok(took < 1900, `closing took ${took.toFixed(0)} ms`);
    await ended;
    for (const suffix of ['-wal', '-shm']) assert.equal(existsSync(f.records + suffix), false, `round ${round}: the thread did not open the file again`);
  }
  const again = new Store(f.path, { records: f.records });
  try { assert.equal(count(again, 'records.client_diagnostics'), 6 * 4 * recordsSettleEvery); assert.equal(again.recordsSettler, undefined, 'a store that has not written starts none'); } finally { again.close(); }
});

// A sweep with much to delete went faster than the thread while no session ran: the log was never whole in the file
// at the moment of a write, so SQLite never started it anew, and it grew for as long as the sweep went.
test('The sweep waits for the thread between its steps: the log of a long sweep stays as small as one step, and a thread that does not answer holds a step back for the limit and no longer', async t => {
  const f = await folder(t), now = Date.now();
  const store = accounts(new Store(f.path, { records: f.records })), alice = store.findUser('alice');
  try {
    const insert = store.db.prepare('INSERT INTO records.client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?)');
    store.db.exec('BEGIN');
    for (let i = 0; i < 4000; i++) { const report = { ...batch('stats'), pad: 'x'.repeat(2000) }; insert.run(alice.id, now - 31 * DAY, report.runId, report.sequence, JSON.stringify(report), 0); }
    store.db.exec('COMMIT');
    store.db.exec('PRAGMA records.wal_checkpoint(TRUNCATE)');
    const exec = t.mock.method(store.db, 'exec'), own = () => exec.mock.calls.filter(call => /wal_checkpoint/.test(call.arguments[0])).length;
    const log = () => statSync(f.records + '-wal').size;
    let most = 0;
    const sweeper = new RetentionSweeper({ store, idle: () => { most = Math.max(most, log()); return true; }, now: () => now });
    const steps = await sweeper.sweep();
    assert.equal(count(store, 'records.client_diagnostics'), 0);
    assert.ok(steps >= 4000 / clientDiagnosticBatch, `${steps} steps`);
    assert.equal(own(), 0, 'the store itself did not wait for the disk');
    assert.deepEqual([...carried(store.recordsSettled), store.recordsSettled.upTo], [...whole, store.recordsSettler.asked], 'the last step is in the file as well');
    // Each of the 125 steps writes about 100 pages; without the wait the log held all of them, 50 MB.
    assert.ok(most < 4 * 1048576, `the log grew to ${most} bytes in ${steps} steps`);
    // No answer: the thread is asked and says nothing.
    t.mock.method(store.recordsSettler.worker, 'postMessage', () => {});
    recordsSettle(store, true);
    const before = performance.now();
    assert.equal(await recordsCarried(store, 60), false);
    const took = performance.now() - before;
    assert.ok(took >= 50 && took < 2000, `waited ${took.toFixed(0)} ms`);
    assert.equal(store.recordsSettler.waits.size, 0, 'nothing is left waiting');
    t.mock.restoreAll();
  } finally { store.close(); }
});

// The thread must not keep a process alive that has nothing else to do: a tool or a test that forgets to close.
test('A process that wrote records and never closed its store ends by itself', async t => {
  const f = await folder(t);
  const script = `
    import { Store } from ${JSON.stringify(new URL('../src/store.mjs', import.meta.url).href)};
    import { receiveClientDiagnostics } from ${JSON.stringify(new URL('../src/client-diagnostics.mjs', import.meta.url).href)};
    import { recordsCarried } from ${JSON.stringify(new URL('../src/records.mjs', import.meta.url).href)};
    const store = new Store(${JSON.stringify(f.path)}, { records: ${JSON.stringify(f.records)} });
    store.addUser({ name: 'alice', passwordHash: 'fixture' });
    for (let i = 1; i <= 16; i++) receiveClientDiagnostics(store, store.findUser('alice'), { protocol: 'client-diagnostics-v1', runId: 'c'.repeat(32), sequence: i, version: '1.1.111', events: [{ time: new Date().toISOString(), event: 'inventory', values: { ok: true } }] });
    console.log(await recordsCarried(store), store.recordsSettler ? 'thread' : 'none', store.recordsSettled?.upTo);
  `;
  const child = spawnSync(process.execPath, ['--no-warnings', '--input-type=module', '-e', script], { encoding: 'utf8', timeout: 30000 });
  assert.equal(child.error, undefined, 'it ended before the limit');
  assert.deepEqual([child.status, child.stdout.trim(), child.stderr.trim()], [0, 'true thread 2', '']);
});

// Finding 2: an error in the move left the Store's start, so the broker did not start at all, at every start.
test('A move that fails leaves the earlier rows where they were, the server starts, and the next start moves them', async t => {
  const f = await folder(t), now = Date.now();
  let store = accounts(new Store(f.path, { records: f.records }));
  const alice = store.findUser('alice').id, [host] = enrolled(store, [149]);
  assert.equal(store.db.prepare('PRAGMA records.synchronous').get().synchronous, 1, 'the records do not wait for the disk');
  store.close();
  // 1.2.125 ran on this data again and left two batches and a Host event in broker.sqlite.
  const reports = ['stats', 'failure'].map(kind => safeClientDiagnosticReport(batch(kind)));
  const previous = new DatabaseSync(f.path);
  reports.forEach((report, index) => previous.prepare('INSERT INTO client_diagnostics(user_id,received_at,run_id,sequence,report,evidence) VALUES(?,?,?,?,?,?)').run(alice, now + index, report.runId, report.sequence, JSON.stringify(report), clientDiagnosticEvidence(report)));
  previous.prepare('INSERT INTO host_diagnostic_events(host_id,received_at,version,row) VALUES(?,?,?,?)').run(host, now, '1.1.112', JSON.stringify(event(1)));
  previous.close();
  // Something in the records file refuses the second batch (a trigger of this test; a full disk ends the statement the same way).
  let file = new DatabaseSync(f.records);
  file.exec(`CREATE TRIGGER refuse BEFORE INSERT ON client_diagnostics WHEN NEW.sequence=${reports[1].sequence} BEGIN SELECT RAISE(ABORT,'refused'); END`);
  file.close();
  store = new Store(f.path, { records: f.records });
  try {
    assert.equal(store.recordsPath, f.records);
    assert.equal(count(store, 'main.client_diagnostics'), 2); assert.equal(count(store, 'main.host_diagnostic_events'), 1);
    assert.equal(count(store, 'records.client_diagnostics'), 0, 'nothing of the statement that failed stays');
    assert.deepEqual(audits(store, 'records_move_failed').map(row => row.actor), ['server']);
    assert.equal(store.db.prepare('PRAGMA records.synchronous').get().synchronous, 1, 'and they do not wait for the disk afterwards either');
    assert.equal(count(store, 'users'), 3, 'the accounts are as they were');
    receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now + 5);
    assert.equal(clientDiagnostics(store, null, now + 6).events.length, 1, 'the server works; the earlier rows are not shown meanwhile');
  } finally { store.close(); }
  file = new DatabaseSync(f.records); file.exec('DROP TRIGGER refuse'); file.close();
  store = new Store(f.path, { records: f.records });
  try {
    assert.equal(count(store, 'main.client_diagnostics'), 0); assert.equal(count(store, 'main.host_diagnostic_events'), 0);
    assert.equal(count(store, 'records.client_diagnostics'), 3); assert.equal(clientDiagnosticCount(store, alice), 3); assert.equal(hostEventCount(store, host), 1);
    assert.equal(audits(store, 'records_move_failed').length, 1, 'said once, for the start that failed');
  } finally { store.close(); }
});

// Finding 4: damage that the start does not read (a page inside the file) was never put aside: every upload was refused
// from then on, across restarts, and the sweep stopped at its first rule of the records.
test('A records file found damaged while the server runs is marked, the sweep goes on to its other tables, and the next start puts the file aside', async t => {
  const f = await folder(t), now = Date.now(), mark = f.records + '.replace';
  let store = accounts(new Store(f.path, { records: f.records }));
  for (let i = 0; i < 40; i++) receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now);
  store.close();
  // The first page of the table of batches is overwritten. A start counts the rows by an index and does not read it.
  let file = new DatabaseSync(f.records);
  const page = file.prepare('PRAGMA page_size').get().page_size, root = file.prepare("SELECT rootpage FROM sqlite_schema WHERE type='table' AND name='client_diagnostics'").get().rootpage;
  file.close();
  for (const suffix of ['-wal', '-shm']) assert.equal(existsSync(f.records + suffix), false, 'closed, so everything is in the file');
  const bytes = readFileSync(f.records); Buffer.alloc(page, 0xff).copy(bytes, (root - 1) * page); writeFileSync(f.records, bytes);
  store = new Store(f.path, { records: f.records });
  try {
    assert.equal(store.recordsPath, f.records);
    assert.deepEqual([audits(store, 'records_file_replaced').length, audits(store, 'records_file_damaged').length, existsSync(mark)], [0, 0, false], 'the start does not see it');
    const refused = error => error.errcode === 11 || (error.errcode & 0xff) === 11;
    assert.throws(() => receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now), refused);
    assert.equal(existsSync(mark), true);
    assert.deepEqual(audits(store, 'records_file_damaged').map(row => row.actor), ['server']);
    assert.throws(() => receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now), refused);
    assert.equal(audits(store, 'records_file_damaged').length, 1, 'checked and said once in a run');
    // The sweep, a month later: its rules of the records fail, and it goes on to the administration record.
    const old = Number(store.db.prepare('INSERT INTO audit_events(created_at,event,actor,subject) VALUES(?,?,?,?)').run(now - 200 * DAY, 'login_failed', 'x', 'y').lastInsertRowid);
    for (let i = 0; i < 100; i++) store.audit('login_succeeded', 'x', 'y', now);
    assert.throws(() => expireClientDiagnostics(store, now + 31 * DAY), refused, 'the first rule of the records fails on this file');
    assert.equal(pruneStep(store, now + 31 * DAY), true);
    assert.equal(store.db.prepare('SELECT count(*) n FROM audit_events WHERE id=?').get(old).n, 0, 'the row of 200 days ago went');
    assert.equal(count(store, 'users'), 3);
  } finally { store.close(); }
  store = new Store(f.path, { records: f.records });
  try {
    const names = await readdir(f.directory);
    assert.equal(existsSync(mark), false);
    assert.equal(names.filter(name => /^records\.sqlite\.damaged-\d+$/.test(name)).length, 1, names.join(' '));
    assert.equal(audits(store, 'records_file_replaced').length, 1);
    receiveClientDiagnostics(store, store.findUser('alice'), batch('failure'), now);
    assert.equal(clientDiagnosticCount(store), 1, 'a new file, and it takes records');
  } finally { store.close(); }
  // Only the newest file that was put aside is kept: each can be a month of records.
  for (const suffix of ['-wal', '-shm']) await rm(f.records + suffix, { force: true });
  await writeFile(f.records, Buffer.alloc(8192, 0x5a));
  await new Promise(resolve => setTimeout(resolve, 5));
  store = new Store(f.path, { records: f.records });
  try {
    const aside = (await readdir(f.directory)).filter(name => /^records\.sqlite\.damaged-\d+$/.test(name));
    assert.equal(aside.length, 1, aside.join(' '));
    assert.equal((await readFile(join(f.directory, aside[0]))).length, 8192, 'the newest one');
  } finally { store.close(); }
});
