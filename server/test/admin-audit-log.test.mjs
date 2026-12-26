// 관리 기록 as the console reads it (src/audit-log.mjs): what comes with the inventory, and the pages of 기록 › 관리 작업.
import test from 'node:test';
import assert from 'node:assert/strict';
import { Store } from '../src/store.mjs';
import { auditPage, auditPageSize } from '../src/audit-log.mjs';
import { eventNames } from '../admin/js/labels.js';
import { auditEntry, routineAudit } from '../admin/js/timeline.js';

const day = 86400000;
function fixture(t) {
  const store = new Store(':memory:');
  t.after(() => store.close());
  store.db.exec('DELETE FROM audit_events');
  return store;
}
const entry = row => auditEntry(row, new Map(), new Map());

test('The inventory brings every failure of the last 7 days, whatever was recorded after it', t => {
  const store = fixture(t), now = Date.now();
  // Every event the console knows, a failed and a successful one of those whose subject decides it.
  const subjects = { display_completed: ['pve-1:failed', 'pve-1:unknown', 'pve-1:succeeded'], registered_hosts_refreshed: ['12', '3:0', '3:1', '20:10', '3:0:proxmox_unreachable'] };
  for (const event of Object.keys(eventNames)) for (const subject of subjects[event] ?? ['pve-1:start']) {
    store.audit(event, 'admin-1', subject, now - 6 * day); store.audit(event, 'admin-1', subject, now - 8 * day);
  }
  for (let n = 0; n < 150; n++) store.audit('login_succeeded', 'admin-1', '', now);
  const rows = store.db.prepare('SELECT * FROM audit_events ORDER BY id').all(), listed = store.auditLog(now), ids = new Set(listed.map(row => row.id));
  const failures = rows.filter(row => entry(row).failure && row.created_at === now - 6 * day);
  assert.ok(failures.length > 25, 'the console still names its failures');
  assert.deepEqual(failures.filter(row => !ids.has(row.id)).map(row => `${row.event} ${row.subject}`), []);
  // Only failures are added to the newest 100, and only of these days (the stops of Windows go back further).
  const older = listed.filter(row => row.created_at < now);
  assert.deepEqual(older.filter(row => !entry(row).failure).map(row => `${row.event} ${row.subject}`), []);
  assert.deepEqual(older.filter(row => row.created_at < now - 7 * day).map(row => row.event), ['windows_stopped']);
  assert.equal(listed.length, 100 + older.length); assert.ok(listed.every((row, i) => !i || row.id < listed[i - 1].id), 'newest first, none twice');
});

test('Thousands of wrong passwords do not hide the other failures of the week', t => {
  const store = fixture(t), now = Date.now();
  store.audit('power_failed', 'admin-1', 'pve-1:start', now - 5 * day);
  for (let n = 0; n < 2000; n++) store.audit('login_failed', 'mallory', '', now - 4 * day + n);
  const rows = store.auditLog(now);
  assert.equal(rows.filter(row => row.event === 'power_failed').length, 1);
  assert.equal(rows.filter(row => row.event === 'login_failed').length, 100); assert.equal(rows[0].created_at, now - 4 * day + 1999);
});

test('The pages of 관리 작업 hold every record of the chosen days once, newest first', t => {
  const store = fixture(t), start = Date.UTC(2026, 6, 1), end = start + 3 * day;
  // Several records in one millisecond, across the edge of a page too, and one just outside each end.
  store.audit('user_created', 'a', 'before', start - 1); store.audit('user_created', 'a', 'after', end);
  for (let n = 0; n < 2 * auditPageSize + 30; n++) store.audit('user_updated', 'a', 'n' + n, start + Math.floor(n / 7) * 60000);
  const read = [];
  for (let page = 1; ; page++) {
    const answer = auditPage(store, { from: start, to: end, page });
    assert.equal(answer.page, page); assert.ok(answer.audit.length <= auditPageSize);
    read.push(...answer.audit);
    if (!answer.more) break;
    assert.equal(answer.audit.length, auditPageSize, 'a page that is not the last one is full');
  }
  assert.equal(read.length, 2 * auditPageSize + 30); assert.equal(new Set(read.map(row => row.id)).size, read.length);
  assert.deepEqual(read.map(row => row.subject), Array.from({ length: read.length }, (_, n) => 'n' + (read.length - 1 - n)));
  assert.deepEqual(auditPage(store, { from: start, to: start + 1 }), { page: 1, pageSize: auditPageSize, more: false, audit: read.slice(-7) });
  assert.deepEqual(auditPage(store, { from: end + 1, to: end + day }).audit, []);
  // A last page that is exactly full says that it is the last one.
  for (let n = 0; n < auditPageSize; n++) store.audit('user_updated', 'a', 'full' + n, end + 2 * day);
  const full = auditPage(store, { from: end + 2 * day, to: end + 3 * day }); assert.deepEqual([full.audit.length, full.more], [auditPageSize, false]);
});

test('The pages leave out what the console hides as bookkeeping, and only that, until it is asked for', t => {
  const store = fixture(t), at = Date.UTC(2026, 6, 1);
  for (const event of Object.keys(eventNames)) for (const subject of ['', '12', '3:0', '3:1', 'proxmox', 'proxmox_sync', 'proxmox_token_status', 'pve-1:start']) store.audit(event, 'a', subject, at);
  const every = [], shown = [];
  for (const [list, routine] of [[every, true], [shown, false]]) for (let page = 1, more = true; more; page++) { const answer = auditPage(store, { from: at, to: at + 1, routine, page }); list.push(...answer.audit); more = answer.more; }
  assert.equal(every.length, store.db.prepare('SELECT count(*) n FROM audit_events').get().n);
  assert.deepEqual(shown, every.filter(row => !routineAudit(row))); assert.ok(shown.length < every.length);
});
