// 관리 기록 (audit_events) as the administrator console reads it.

// What the console calls a failure: admin/js/labels.js auditFailures, and the two events whose subject decides it
// (admin/js/timeline.js auditEntry). test/admin-audit-log.test.mjs compares both sides.
const failures = ['mfa_failed', 'mfa_locked', 'backup_reauthentication_failed', 'backup_restore_failed', 'backup_restore_access_failed', 'login_failed', 'power_failed', 'power_no_graphics', 'pc_power_refused', 'pc_power_timeout',
  'pc_wake_failed', 'pc_awake_failed', 'pc_wake_timeout', 'host_update_failed', 'host_update_rejected', 'host_auto_update_stopped', 'server_auto_update_stopped', 'host_update_unknown', 'host_update_expired',
  'host_request_rejected', 'host_channel_closed', 'windows_stopped', 'host_machine_changed', 'session_resume_expired', 'stream_console_identity_refused',
  'records_file_replaced', 'records_file_unavailable', 'records_disk_low', 'records_file_damaged', 'records_move_failed'];
const failed = `(event IN (${failures.map(event => `'${event}'`).join(',')}) OR (event='display_completed' AND subject NOT LIKE '%:succeeded')
  OR (event='registered_hosts_refreshed' AND subject LIKE '%:%' AND subject NOT LIKE '%:0'))`;

// What every page gets with the inventory, newest first: the newest 100 and, whatever came after them,
// - the failures of the last 7 days: 홈, 문제 찾기 and a desktop's window say how many there were, or that there were
//   none. At most 100 of a kind, so that somebody guessing passwords does not hide the rest;
// - the stops of Windows (host-diagnostics.mjs windowsStopSubject): a desktop that stops twice a month is seen only in
//   months of records, and 100 rows are a day or two.
export function latestAudit(store, now = Date.now()) {
  return store.db.prepare(`SELECT * FROM audit_events WHERE id IN (SELECT id FROM (SELECT id FROM audit_events ORDER BY id DESC LIMIT 100)
    UNION SELECT id FROM (SELECT id,row_number() OVER (PARTITION BY event ORDER BY created_at DESC,id DESC) AS place FROM audit_events WHERE created_at>=? AND ${failed}) WHERE place<=100
    UNION SELECT id FROM (SELECT id FROM audit_events WHERE event='windows_stopped' ORDER BY id DESC LIMIT 200)) ORDER BY id DESC`).all(now - 7 * 86400000);
}

// 기록 › 관리 작업: everything recorded from `from` until before `to` (epoch milliseconds: the days of the browser, whose
// time the list shows), newest first, one page at a time.
export const auditPageSize = 200, auditMaxPage = 500;
// Bookkeeping, as the console's 자동 동기화 기록 (timeline.js routineAudit). Servers up to 1.2.115 wrote two such rows each
// time a page was opened: left to the console, they would fill page after page with nothing to show. From the second Proxmox on
// the kept findings end in its number (proxmox-connections.mjs).
const routineRow = `(event='proxmox_synchronized' OR (event='registered_hosts_refreshed' AND subject NOT LIKE '%:%') OR (event='integration_updated' AND (subject IN ('proxmox_sync','proxmox_token_status') OR ((subject GLOB 'proxmox_sync:[1-9]*' OR subject GLOB 'proxmox_token_status:[1-9]*') AND substr(subject,instr(subject,':')+1) NOT GLOB '*[^0-9]*'))))`;
export function auditPage(store, { from, to, routine = false, page = 1 }) {
  if (!(from < to) || page > auditMaxPage) return null;
  const rows = store.db.prepare(`SELECT * FROM audit_events WHERE created_at>=? AND created_at<?${routine ? '' : ` AND NOT ${routineRow}`} ORDER BY created_at DESC,id DESC LIMIT ? OFFSET ?`)
    .all(from, to, auditPageSize + 1, (page - 1) * auditPageSize);
  return { page, pageSize: auditPageSize, more: rows.length > auditPageSize, audit: rows.slice(0, auditPageSize) };
}
