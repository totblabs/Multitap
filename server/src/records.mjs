// records-file-v1 (1.2.126): what the apps report (client-diagnostics.mjs) and each Host's events
// (host-diagnostics.mjs) are kept in a database file of their own, `records.sqlite` beside
// `broker.sqlite`, attached to the store's connection under the name `records`.
//
// Why a file of their own. These rows are kept for 30 days and are by far the largest thing the broker
// stores (measured on the server in use, 2026-12-30: 3,400 app batches of 2.4 KB and 2,800 Host events
// a day; 30 days are about 300 MB beside a 9 MB database). Everything that copies or checks the whole
// database would grow with them: the copy an update makes while no server answers, the snapshot of a
// backup, the copy a restore keeps. In a file of their own they cost none of that, and they are the one
// thing a server can lose without losing an account, an assignment or a setting.
//
// What follows from it:
// - Every statement names them as records.client_diagnostics and records.host_diagnostic_events. The
//   tables of the same names in broker.sqlite stay, empty: a broker before 1.2.126 that is started on
//   this data again (an update that went back) finds them and writes to them, and the next start of this
//   one moves those rows over.
// - A row cannot point at an account or a Host across two files, so nothing is deleted with them at
//   once. Rows of an account or Host that is gone are never shown (every read goes through `users` or a
//   Host's own id) and the retention sweep removes them in small steps (retention.mjs).
// - How many rows an account or a Host has is counted by triggers into two small tables. A count over
//   the rows themselves took 10 ms for one account at 65,000 batches, on every upload.
// - Which desktops a batch is about is written beside it by a trigger, so one desktop's records are read
//   by an index and not by searching the text of every batch (2.1 s at 260,000 batches).
// - Only the broker itself opens the file (index.mjs). Every other Store (tests, the backup helper, the
//   restore and account commands) gets an empty one in memory and never moves a row.
import { chmodSync, readFileSync, readdirSync, renameSync, statfsSync, unlinkSync, writeFileSync } from 'node:fs';
import { basename, dirname, join } from 'node:path';
import { Worker } from 'node:worker_threads';

export const recordsFileName = 'records.sqlite';
// Kept 30 days. An account that streams three desktops all day sends about 2,400 batches a day
// (72,000 in 30 days) and the busiest Host 1,200 events a day (36,000): the limits are about twice that.
// `clientNewest` batches of an account stay whatever they hold (client-diagnostics.mjs); a Host's view
// shows its newest `hostShown` events.
export const recordLimits = Object.freeze({ days: 30, clientPerUser: 131072, clientTotal: 524288, clientNewest: 384, hostEvents: 65536, hostShown: 500 });
// The limits of a broker that could not open its file and keeps the records in memory for that run: what 1.2.125
// kept, some megabytes. A month of records is 300 MB, more than the container may use.
export const memoryRecordLimits = Object.freeze({ clientPerUser: 1024, clientTotal: 4096, hostEvents: 500 });
// A test gives a store smaller limits: store.recordLimits = { clientPerUser: 8 }.
export const limitsOf = store => store.recordLimits ? { ...recordLimits, ...store.recordLimits } : recordLimits;
export const recordRetentionMs = store => limitsOf(store).days * 86400000;
// One statement deletes at most this many rows that are past their time or over a limit, so no upload
// and no Host report waits for a long delete; the sweep takes the rest. In a month that is full one row
// goes for each that comes, so eight are room enough (64 batches of 2.4 KB took 9 ms, and 90 ms when
// SQLite then carried its log over).
export const recordStep = 8;
// After every few transactions that wrote records their log is carried over into the file (a passive
// checkpoint). Left to itself SQLite does that once the log holds 1,000 pages, all 4 MB in one go and
// inside whichever upload happens to be the one (80 ms measured, and 90 to 600 ms after many deletes);
// a few pages at a time it was 10 ms. Called after the transaction has ended, never inside one. The
// sweep, which deletes many rows in a step, asks for it after each step (`now`).
//
// Who carries it over: a thread of its own (records-settle-worker.mjs), started at the first time it is
// needed. It waits for the disk twice, the log and then the file: 9 ms for those few pages on the
// development PC, and 30 to 150 ms seven times in 40,000 uploads, in the thread that relays input and the
// streams without UDP. The store only asks. What is left to the store's thread is one wait for the disk
// when the log starts anew (SQLite writes its first page down), not the copying. Without that thread (it
// could not start, it ended, or it answered with an error) the store does it itself;
// `store.recordsSettleOwn = true` asks for that.
export const recordsSettleEvery = 8;
function settler(store) {
  if (store.recordsSettler !== undefined) return store.recordsSettler;
  store.recordsSettler = null;
  try {
    const closed = new SharedArrayBuffer(4);
    // --no-warnings: the thread would say once more that SQLite is experimental.
    const worker = new Worker(new URL('./records-settle-worker.mjs', import.meta.url), { workerData: { path: store.recordsPath, closed }, execArgv: ['--no-warnings'] });
    // asked, done: the number of the newest request, and the one the thread's last answer began with.
    const thread = { worker, closed: new Int32Array(closed), asked: 0, done: 0, waits: new Set() };
    const gone = () => { if (store.recordsSettler === thread) store.recordsSettler = null; release(thread); };
    worker.on('message', state => {
      store.recordsSettled = state;
      // A thread that cannot do it (it cannot open the file, the disk refuses) is not asked again.
      if (state.error !== undefined) { gone(); try { worker.postMessage('close'); } catch { /* ended already */ } return; }
      thread.done = state.upTo;
      for (const wait of [...thread.waits]) wait();
    });
    worker.on('error', gone); worker.on('exit', gone);
    // After the listeners: one for 'message' makes the thread keep the process alive again.
    worker.unref();
    store.recordsSettler = thread;
  } catch { /* the store does it itself */ }
  return store.recordsSettler;
}
// Nobody waits for a thread that is gone.
function release(thread) { thread.done = Infinity; for (const wait of [...thread.waits]) wait(); }
export function recordsSettle(store, now = false) {
  if (!store.recordsPath || store.recordsPath === ':memory:' || store.db.isTransaction) return;
  store.recordWrites = (store.recordWrites ?? 0) + 1;
  if (!now && store.recordWrites % recordsSettleEvery) return;
  const thread = store.recordsSettleOwn ? null : settler(store);
  if (thread) { try { thread.worker.postMessage(++thread.asked); return; } catch { store.recordsSettler = null; release(thread); } }
  try { store.db.exec('PRAGMA records.wal_checkpoint(PASSIVE)'); } catch { /* carried over at the next one, or by SQLite itself */ }
}
// What the sweep waits for between two of its steps: the thread has looked at everything asked of it so
// far. A sweep with much to delete, whose steps follow one another while no session runs, is faster than
// the thread. Then the log is never whole in the file at the moment of a write, SQLite never starts it
// anew, and it grows for as long as the sweep goes (80 MB in 300 steps, measured). True at once without a
// thread; false after `limitMs`, whatever the thread does, so that a sweep is slowed and never stopped.
export function recordsCarried(store, limitMs = 2000) {
  const thread = store.recordsSettler;
  if (!thread || thread.done >= thread.asked) return Promise.resolve(true);
  const upTo = thread.asked;
  return new Promise(resolve => {
    const end = value => { clearTimeout(timer); thread.waits.delete(wait); resolve(value); };
    const wait = () => { if (thread.done >= upTo) end(true); };
    const timer = setTimeout(() => end(false), limitMs);
    thread.waits.add(wait);
  });
}
// Before the store's connection closes. The thread closes its connection first and says so: the files are
// free at once (a folder removed right after, on Windows), and the last connection SQLite closes, which
// carries the whole log over, is the store's. Two seconds are what a carry-over in progress may take; a
// thread that has not answered by then is ended as it is, and the log stays for the next start.
export function recordsClose(store) {
  const thread = store.recordsSettler;
  store.recordsSettler = null;
  if (!thread) return;
  release(thread);
  try { thread.worker.postMessage('close'); Atomics.wait(thread.closed, 0, 0, 2000); } catch { /* ended already */ }
  thread.worker.terminate().catch(() => {});
}

// Is this event (a JSON object, as SQL text) anything but routine polling and statistics? The same rule as
// client-diagnostics.mjs routineInventory, for the rows that are ranked in SQL.
export const evidenceEventSql = value => `(json_type(${value},'$.code') IS NOT NULL OR NOT (json_extract(${value},'$.event') IN ('streamStats','streamStall') OR (json_extract(${value},'$.event')='inventory' AND json_extract(${value},'$.values.ok') IS 1)))`;

const schema = `
CREATE TABLE IF NOT EXISTS records.client_diagnostics (
  id INTEGER PRIMARY KEY, user_id TEXT NOT NULL, received_at INTEGER NOT NULL, run_id TEXT NOT NULL, sequence INTEGER NOT NULL,
  report TEXT NOT NULL CHECK(length(report)<=16384), evidence INTEGER, UNIQUE(user_id,run_id,sequence));
CREATE INDEX IF NOT EXISTS records.client_diagnostics_received ON client_diagnostics(received_at);
CREATE INDEX IF NOT EXISTS records.client_diagnostics_user ON client_diagnostics(user_id);
CREATE INDEX IF NOT EXISTS records.client_diagnostics_user_evidence ON client_diagnostics(user_id,evidence);
CREATE INDEX IF NOT EXISTS records.client_diagnostics_evidence ON client_diagnostics(evidence);
CREATE TABLE IF NOT EXISTS records.client_diagnostic_counts (user_id TEXT PRIMARY KEY, batches INTEGER NOT NULL) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS records.client_diagnostic_desktops (
  desktop_id TEXT NOT NULL, batch_id INTEGER NOT NULL, evidence INTEGER, PRIMARY KEY(desktop_id,batch_id)) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS records.client_diagnostic_desktops_batch ON client_diagnostic_desktops(batch_id);
CREATE INDEX IF NOT EXISTS records.client_diagnostic_desktops_evidence ON client_diagnostic_desktops(desktop_id,evidence,batch_id);
CREATE TABLE IF NOT EXISTS records.host_diagnostic_events (
  id INTEGER PRIMARY KEY, host_id TEXT NOT NULL, received_at INTEGER NOT NULL, version TEXT NOT NULL, row TEXT NOT NULL CHECK(length(row)<=2048), UNIQUE(host_id,row));
CREATE INDEX IF NOT EXISTS records.host_diagnostic_events_received ON host_diagnostic_events(received_at);
CREATE INDEX IF NOT EXISTS records.host_diagnostic_events_host ON host_diagnostic_events(host_id);
CREATE TABLE IF NOT EXISTS records.host_diagnostic_event_counts (host_id TEXT PRIMARY KEY, events INTEGER NOT NULL) WITHOUT ROWID;
-- The triggers are made anew at every start, so a later version's rule is the one that runs.
-- A desktop's row says whether the batch holds evidence OF THAT DESKTOP: a batch of one desktop's statistics and
-- another's failure is evidence for the second only, and the first one's view does not read it to find nothing.
-- An event that is no object, or a report that is no JSON, names no desktop (CASE is evaluated in order).
DROP TRIGGER IF EXISTS records.client_diagnostics_added;
CREATE TRIGGER records.client_diagnostics_added AFTER INSERT ON client_diagnostics BEGIN
  INSERT INTO client_diagnostic_counts(user_id,batches) VALUES(NEW.user_id,1) ON CONFLICT(user_id) DO UPDATE SET batches=batches+1;
  INSERT OR IGNORE INTO client_diagnostic_desktops(desktop_id,batch_id,evidence)
    SELECT json_extract(e.v,'$.desktopId'),NEW.id,max(CASE WHEN ${evidenceEventSql('e.v')} THEN 1 ELSE 0 END)
    FROM (SELECT CASE WHEN event.type='object' THEN event.value ELSE '{}' END v FROM json_each(CASE WHEN json_valid(NEW.report) THEN NEW.report ELSE '{}' END,'$.events') event) e
    WHERE json_type(e.v,'$.desktopId')='text' GROUP BY 1;
END;
DROP TRIGGER IF EXISTS records.client_diagnostics_removed;
CREATE TRIGGER records.client_diagnostics_removed AFTER DELETE ON client_diagnostics BEGIN
  UPDATE client_diagnostic_counts SET batches=batches-1 WHERE user_id=OLD.user_id;
  DELETE FROM client_diagnostic_counts WHERE user_id=OLD.user_id AND batches<=0;
  DELETE FROM client_diagnostic_desktops WHERE batch_id=OLD.id;
END;
DROP TRIGGER IF EXISTS records.host_diagnostic_events_added;
CREATE TRIGGER records.host_diagnostic_events_added AFTER INSERT ON host_diagnostic_events BEGIN
  INSERT INTO host_diagnostic_event_counts(host_id,events) VALUES(NEW.host_id,1) ON CONFLICT(host_id) DO UPDATE SET events=events+1;
END;
DROP TRIGGER IF EXISTS records.host_diagnostic_events_removed;
CREATE TRIGGER records.host_diagnostic_events_removed AFTER DELETE ON host_diagnostic_events BEGIN
  UPDATE host_diagnostic_event_counts SET events=events-1 WHERE host_id=OLD.host_id;
  DELETE FROM host_diagnostic_event_counts WHERE host_id=OLD.host_id AND events<=0;
END;`;
// The triggers are part of the file, so whatever writes a row keeps the counts. At every start their sums
// are held against the number of rows (10 ms at 260,000 batches and 400,000 events) and, should they
// differ, the counts are made anew (140 ms at that size).
const sums = `SELECT (SELECT count(*) FROM records.client_diagnostics)-(SELECT coalesce(sum(batches),0) FROM records.client_diagnostic_counts) batches,
  (SELECT count(*) FROM records.host_diagnostic_events)-(SELECT coalesce(sum(events),0) FROM records.host_diagnostic_event_counts) events`;
const recount = `
DELETE FROM records.client_diagnostic_counts;
INSERT INTO records.client_diagnostic_counts(user_id,batches) SELECT user_id,count(*) FROM records.client_diagnostics INDEXED BY client_diagnostics_user GROUP BY user_id;
DELETE FROM records.host_diagnostic_event_counts;
INSERT INTO records.host_diagnostic_event_counts(host_id,events) SELECT host_id,count(*) FROM records.host_diagnostic_events INDEXED BY host_diagnostic_events_host GROUP BY host_id;`;

function open(db, path) {
  db.prepare('ATTACH DATABASE ? AS records').run(path);
  try {
    // synchronous=NORMAL: a commit does not wait for the disk (the file stays whole after a power cut and may
    // lose its last moments), but for the first one after the log has started anew, which waits once.
    // 6,000 commits a day are these rows; none of them is worth a wait at each in the thread that also
    // relays input and the streams without UDP.
    if (path !== ':memory:') db.exec('PRAGMA records.journal_mode=WAL; PRAGMA records.synchronous=NORMAL;');
    db.exec(schema);
    const off = db.prepare(sums).get();
    if (off.batches || off.events) { db.exec('BEGIN IMMEDIATE'); try { db.exec(recount); db.exec('COMMIT'); } catch (error) { db.exec('ROLLBACK'); throw error; } }
  } catch (error) { try { db.exec('DETACH DATABASE records'); } catch { /* nothing was attached */ } throw error; }
}
// SQLite's "file is not a database" (26) and "database disk image is malformed" (11).
const damaged = error => error?.errcode === 26 || error?.errcode === 11 || (error?.errcode & 0xff) === 11;
const codeOf = error => String(error?.errcode ?? error?.code ?? 'unknown').slice(0, 40);
// The file, its log and its index go aside under one new name. Only the newest such set is kept: each can be
// a month of records.
function putAside(path, now) {
  try { for (const name of readdirSync(dirname(path))) if (name.startsWith(`${basename(path)}.damaged-`)) { try { unlinkSync(join(dirname(path), name)); } catch { /* stays */ } } } catch { /* no list, nothing removed */ }
  for (const suffix of ['', '-wal', '-shm']) { try { renameSync(path + suffix, `${path}.damaged-${now}${suffix}`); } catch { /* not there */ } }
}
// A small file beside the records: a statement found them damaged while the server ran (recordsFault), and the
// next start puts them aside before it opens them. Holds SQLite's code.
const markOf = path => `${path}.replace`;

// Called at the end of the Store's start. `path` is the file, or ':memory:' for a store that is not the
// broker's own. A file that is not a database is put aside under another name and a new one started:
// these records must never keep the server from starting. For any other failure (no room, no right to
// write) the server runs with the records in memory until its next start, and keeps as few as 1.2.125 did.
// Each is said in the administration record.
export function installRecords(store, path = ':memory:', now = Date.now()) {
  const db = store.db, said = [];
  store.recordsPath = path;
  if (path !== ':memory:') {
    let marked = null;
    try { marked = readFileSync(markOf(path), 'utf8').slice(0, 40) || 'unknown'; } catch { /* no mark: the usual start */ }
    // The mark goes first: a mark that cannot be removed must not put a new file aside at every start.
    if (marked !== null) { try { unlinkSync(markOf(path)); putAside(path, now); said.push(['records_file_replaced', marked]); } catch { /* opened as it is */ } }
  }
  try { open(db, path); }
  catch (error) {
    if (path === ':memory:') throw error;
    let event = 'records_file_unavailable';
    if (damaged(error)) {
      event = 'records_file_replaced';
      putAside(path, now);
      try { open(db, path); } catch { event = 'records_file_unavailable'; }
    }
    if (event === 'records_file_unavailable') { store.recordsPath = ':memory:'; store.recordLimits = { ...memoryRecordLimits, ...store.recordLimits }; open(db, ':memory:'); }
    said.push([event, codeOf(error)]);
  }
  if (store.recordsPath !== ':memory:') {
    try { chmodSync(path, 0o600); } catch { /* as the file was made */ }
    const failed = moveEarlierRows(db);
    if (failed) said.push(['records_move_failed', codeOf(failed)]);
  }
  for (const [event, subject] of said) { try { store.audit(event, 'server', subject, now); } catch { /* the start goes on */ } }
}

// Rows that a broker before 1.2.126 wrote into broker.sqlite: once after the update, and again after an
// update that went back for a while. In the order they came, behind what is here already.
// The two files do not commit as one. So the rows are written into the records file, and are on its disk
// (synchronous=FULL for these statements), before they leave broker.sqlite. A start that ends in between
// finds them in both, and the unique keys drop the second copy. Whatever goes wrong, the rows stay where
// they were, the server starts, and the next start tries again; the error is returned to be said.
const earlier = [['client_diagnostics', 'user_id,received_at,run_id,sequence,report,evidence'], ['host_diagnostic_events', 'host_id,received_at,version,row']];
function moveEarlierRows(db) {
  let failed = null;
  try {
    const tables = earlier.filter(([table]) => db.prepare(`SELECT 1 FROM main.${table} LIMIT 1`).get());
    if (!tables.length) return null;
    db.exec('PRAGMA records.synchronous=FULL');
    for (const [table, columns] of tables) {
      db.exec(`INSERT OR IGNORE INTO records.${table}(${columns}) SELECT ${columns} FROM main.${table} ORDER BY id`);
      db.exec(`DELETE FROM main.${table}`);
    }
  } catch (error) { failed = error; }
  try { db.exec('PRAGMA records.synchronous=NORMAL'); } catch { /* as it was set */ }
  return failed;
}

// A statement on the records failed while the server ran. If SQLite calls the file damaged, and a check of
// the file agrees, it is marked: the next start puts it aside and begins a new one (a file in use is not
// taken away under the statements that hold it). The check reads the whole file, so it is made once in a
// run, and never inside a transaction. Every caller goes on as it did before: an upload is refused, a
// Host's report keeps its newest state, the sweep goes on to its other tables.
export function recordsFault(store, error, now = Date.now()) {
  if (!damaged(error) || !store.recordsPath || store.recordsPath === ':memory:' || store.recordsChecked || store.db.isTransaction) return false;
  store.recordsChecked = true;
  let bad = true;
  try { bad = store.db.prepare('PRAGMA records.quick_check(1)').get()?.quick_check !== 'ok'; } catch { /* a file that cannot even be checked */ }
  if (!bad) return false;
  try { writeFileSync(markOf(store.recordsPath), codeOf(error), { mode: 0o600 }); } catch { return false; }
  try { store.audit('records_file_damaged', 'server', codeOf(error), now); } catch { /* the mark is what counts */ }
  return true;
}

// records-room-v1: with less than this free on the records' disk they stop growing: each new row takes
// the place of an old one (client-diagnostics.mjs, host-diagnostics.mjs). The server's own database
// needs that room more. Asked of the disk at most once a minute, and said in the administration record
// at most once a day, however often the free room goes over and under the line.
export const recordsRoomBytes = 1024 * 1024 * 1024, recordsRoomCheckMs = 60000, recordsRoomSaidMs = 86400000;
export function recordsFull(store, now = Date.now()) {
  const own = typeof store.recordsFree === 'function'; // a test's own disk: the bytes free
  if (!own && (!store.recordsPath || store.recordsPath === ':memory:')) return false;
  const seen = store.recordsRoomSeen;
  if (seen && now - seen.at < recordsRoomCheckMs && now >= seen.at) return seen.full;
  let full = false;
  try {
    if (own) full = store.recordsFree() < recordsRoomBytes;
    else { const disk = statfsSync(dirname(store.recordsPath), { bigint: true }); full = disk.bavail * disk.bsize < BigInt(recordsRoomBytes); }
  } catch { /* a disk that does not say is not called full */ }
  const said = store.recordsRoomSaid;
  if (full && !seen?.full && !(said !== undefined && now >= said && now - said < recordsRoomSaidMs)) {
    try { store.audit('records_disk_low', 'server', String(recordsRoomBytes), now); store.recordsRoomSaid = now; } catch { /* said next time */ }
  }
  store.recordsRoomSeen = { at: now, full };
  return full;
}
