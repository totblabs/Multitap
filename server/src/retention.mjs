import { boundClientDiagnostics, expireClientDiagnostics } from './client-diagnostics.mjs';
import { expireHostEvents, dropOldestHostEvents } from './host-diagnostics.mjs';
import { limitsOf, recordsCarried, recordsFault, recordsSettle } from './records.mjs';
import { usageRetentionMs, usageRowsKept } from './usage.mjs';
import { noticeRetentionRules } from './notices.mjs';

// Retention of the broker's diagnostic and audit tables. Every limit keeps at
// least what the administrator console says it shows.
// - records.client_diagnostics: 30 days; 131,072 batches per account and
//   524,288 in all (records.mjs), enforced a few rows at a time on each upload
//   (client-diagnostics.mjs) and finished here. Batches of an account that is
//   gone are never shown and go here: the records are a file of their own, so
//   they are not deleted with the account at once.
// - host_diagnostics: the latest report of each enrolled Host, whatever its age
//   (the console shows it as stale); a revoked Host's report is never shown.
// - records.host_diagnostic_events: 30 days and 65,536 per Host
//   (host-diagnostics.mjs); the history of a Host that is revoked or gone is
//   never shown and goes here.
// - audit_events: 180 days and at most 500,000 rows; the newest 100 (관리 기록
//   in the console) always stay.
// - usage_logins, usage_connections (모니터링, usage.mjs): 2 years
//   and at most 2,000,000 rows each, the oldest first.
//   A sign-in or connection that is still running is never deleted.
// - notices (공지, notices.mjs): 180 days and at most 2,000 rows; one that still
//   shows is never deleted. Who received a notice goes 30 days after its end;
//   the counts stay on the notice.
export const auditRetentionMs = 180 * 86400000, auditRowsKept = 500000, auditNewestKept = 100;
// One step deletes at most this many rows from one table. Client batches are up
// to 16 KB each, so they go 32 at a time (p95 ~2 ms per step at 100k rows).
export const retentionBatch = 500, clientDiagnosticBatch = 32;
// Host events of the records file go 64 at a time: a month of them is many more rows than the 7 days were.
export const hostEventBatch = 64;

// Ids below this one may go: everything but the newest auditNewestKept rows.
const auditCutoff = store => store.db.prepare(`SELECT id FROM audit_events ORDER BY id DESC LIMIT 1 OFFSET ${auditNewestKept - 1}`).get()?.id ?? 0;
// A rule of the records file. Should it fail (a damaged file, a full disk), the sweep goes on to the tables after
// it: sign-in, audit and usage rows must not pile up because the records cannot be read. A damaged file is marked
// for the next start (records.mjs recordsFault).
const ofRecords = rule => (store, now) => { try { return rule(store, now); } catch (error) { recordsFault(store, error, now); return 0; } };
const rules = [
  (store, now) => store.pruneReplacedSessions(now, retentionBatch),
  ...[(store, now) => expireClientDiagnostics(store, now, clientDiagnosticBatch),
  store => boundClientDiagnostics(store, null, limitsOf(store).clientTotal, clientDiagnosticBatch),
  // Who is over a limit, and whose account or Host is gone, is read from the small tables of counts
  // (records.mjs), never by going through the rows.
  store => {
    const limit = limitsOf(store).clientPerUser, over = store.db.prepare('SELECT user_id FROM records.client_diagnostic_counts WHERE batches>? LIMIT 1').get(limit);
    return over ? boundClientDiagnostics(store, over.user_id, limit, clientDiagnosticBatch) : 0;
  },
  store => {
    const gone = store.db.prepare('SELECT c.user_id FROM records.client_diagnostic_counts c WHERE NOT EXISTS (SELECT 1 FROM users u WHERE u.id=c.user_id) LIMIT 1').get();
    return gone ? store.db.prepare('DELETE FROM records.client_diagnostics WHERE id IN (SELECT id FROM records.client_diagnostics INDEXED BY client_diagnostics_user WHERE user_id=? LIMIT ?)').run(gone.user_id, clientDiagnosticBatch).changes : 0;
  }].map(ofRecords),
  store => store.db.prepare('DELETE FROM host_diagnostics WHERE host_id IN (SELECT d.host_id FROM host_diagnostics d JOIN hosts h ON h.id=d.host_id WHERE h.revoked=1 LIMIT ?)').run(retentionBatch).changes,
  ...[(store, now) => expireHostEvents(store, now, hostEventBatch),
  store => {
    const limit = limitsOf(store).hostEvents, over = store.db.prepare('SELECT host_id,events FROM records.host_diagnostic_event_counts WHERE events>? LIMIT 1').get(limit);
    return over ? dropOldestHostEvents(store, over.host_id, over.events - limit, hostEventBatch) : 0;
  },
  store => {
    const gone = store.db.prepare('SELECT c.host_id,c.events FROM records.host_diagnostic_event_counts c WHERE NOT EXISTS (SELECT 1 FROM hosts h WHERE h.id=c.host_id AND h.revoked=0) LIMIT 1').get();
    return gone ? dropOldestHostEvents(store, gone.host_id, gone.events, hostEventBatch) : 0;
  }].map(ofRecords),
  (store, now) => store.db.prepare('DELETE FROM audit_events WHERE id IN (SELECT id FROM audit_events WHERE created_at<? AND id<? LIMIT ?)').run(now - auditRetentionMs, auditCutoff(store), retentionBatch).changes,
  (store, now) => store.db.prepare('DELETE FROM usage_logins WHERE id IN (SELECT id FROM usage_logins WHERE started_at<? AND token_hash IS NULL LIMIT ?)').run(now - usageRetentionMs, retentionBatch).changes,
  (store, now) => store.db.prepare('DELETE FROM usage_connections WHERE id IN (SELECT id FROM usage_connections WHERE started_at<? AND ended_at IS NOT NULL LIMIT ?)').run(now - usageRetentionMs, retentionBatch).changes,
  // Ids only grow (AUTOINCREMENT), so the newest usageRowsKept ids are at most that many rows.
  ...['usage_logins WHERE token_hash IS NULL', 'usage_connections WHERE ended_at IS NOT NULL'].map(scope => store => {
    const table = scope.split(' ')[0], { last } = store.db.prepare(`SELECT max(id) last FROM ${table}`).get();
    return last > usageRowsKept ? store.db.prepare(`DELETE FROM ${table} WHERE id IN (SELECT id FROM ${scope} AND id<=? ORDER BY id LIMIT ?)`).run(last - usageRowsKept, retentionBatch).changes : 0;
  }),
  ...noticeRetentionRules(retentionBatch),
  // Audit ids only grow and only the oldest are deleted, so the newest
  // auditRowsKept ids are at most that many rows (no count(*) scan).
  store => {
    const { last } = store.db.prepare('SELECT max(id) last FROM audit_events').get();
    return last > auditRowsKept ? store.db.prepare('DELETE FROM audit_events WHERE id IN (SELECT id FROM audit_events WHERE id<=? AND id<? ORDER BY id LIMIT ?)').run(last - auditRowsKept, auditCutoff(store), retentionBatch).changes : 0;
  },
];

// Deletes one small batch from the first table that has expired rows; false
// once nothing is left to delete.
export function pruneStep(store, now = Date.now()) {
  for (const rule of rules) if (Number(rule(store, now)) > 0) { recordsSettle(store, true); return true; }
  return false;
}

// Hourly, while no remote session is running; after a day without such a
// moment it runs anyway. Steps yield to the event loop between batches. The log
// of a step that deleted records is carried over by the records' own thread
// (about 20 ms), and the next step waits for that: steps that follow one another
// faster than the thread carries them over let the log grow for as long as the
// sweep goes (records.mjs recordsCarried). While a session is running the steps
// are a quarter of a second apart as well.
export class RetentionSweeper {
  constructor({ store, idle = () => true, intervalMs = 3600000, forceAfterMs = 86400000, busyPauseMs = 250, now = Date.now }) {
    Object.assign(this, { store, idle, intervalMs, forceAfterMs, busyPauseMs, now, timer: null, closed: false });
    this.lastSweep = now();
  }
  start() { this.schedule(); return this; }
  schedule() {
    clearTimeout(this.timer);
    if (this.closed) return;
    this.timer = setTimeout(() => void this.tick(), this.intervalMs); this.timer.unref?.();
  }
  async tick() {
    if (!this.closed && (this.idle() || this.now() - this.lastSweep >= this.forceAfterMs)) await this.sweep();
    this.schedule();
  }
  async sweep() {
    let steps = 0;
    try {
      while (!this.closed && pruneStep(this.store, this.now())) {
        steps++;
        await recordsCarried(this.store);
        await new Promise(resolve => { if (this.idle()) setImmediate(resolve); else setTimeout(resolve, this.busyPauseMs).unref?.(); });
      }
    }
    catch { /* The rows stay for the next sweep. */ }
    this.lastSweep = this.now();
    return steps;
  }
  close() { this.closed = true; clearTimeout(this.timer); }
}
