// Every audit event the broker records has a Korean name in the admin console. One without a name
// (console, 2-step sign-in, idle sign-out, permission and sound card changes are easy to miss) shows its raw code in
// 활동 기록 because eventLabel falls back to the code.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readdir, readFile } from 'node:fs/promises';
import { eventNames, eventLabel } from '../admin/js/labels.js';

const source = new URL('../src/', import.meta.url);

test('every audit event recorded in server/src has a name', async () => {
  const names = new Set();
  for (const file of (await readdir(source)).filter(name => name.endsWith('.mjs'))) {
    const text = await readFile(new URL(file, source), 'utf8');
    // The first argument of audit(...) up to its first comma: a literal or a choice between literals.
    for (const call of text.matchAll(/\baudit\(([^,()]*),/g)) for (const literal of call[1].matchAll(/'([a-z][a-z0-9_]*)'/g)) names.add(literal[1]);
  }
  // Console relay events reach audit() through a variable (console-relay.mjs).
  for (const name of ['console_granted', 'console_ready', 'console_ended', 'console_taken_over']) names.add(name);
  // What became of the records file at a start reaches audit() through a variable (records.mjs).
  for (const name of ['records_file_replaced', 'records_file_unavailable', 'records_move_failed']) names.add(name);
  for (const name of ['records_disk_low', 'records_file_damaged']) assert.ok(names.has(name), name);
  // A save of the access settings on a Docker Compose install records through the hook http.mjs gives it (self-access.mjs record()).
  const selfAccess = await readFile(new URL('self-access.mjs', source), 'utf8');
  for (const call of selfAccess.matchAll(/\bthis\.record\('([a-z][a-z0-9_]*)'/g)) names.add(call[1]);
  for (const name of ['server_access_outside_started', 'server_access_outside_confirmed', 'server_access_outside_expired', 'server_access_rolled_back']) assert.ok(names.has(name), name);
  // The life of a Proxmox connection is recorded through one function, which writes the subject (admin-proxmox.mjs record()).
  const connections = await readFile(new URL('admin-proxmox.mjs', source), 'utf8');
  for (const call of connections.matchAll(/\brecord\(([^,()]*),/g)) for (const literal of call[1].matchAll(/'([a-z][a-z0-9_]*)'/g)) names.add(literal[1]);
  for (const name of ['added', 'changed', 'renamed', 'removed', 'off', 'on']) assert.ok(names.has('proxmox_connection_' + name), name);
  assert.ok(names.size > 40, 'the scan found the audit calls');
  const unnamed = [...names].filter(name => !Object.hasOwn(eventNames, name)).sort();
  assert.deepEqual(unnamed, []);
  for (const name of names) assert.match(eventLabel(name), /[가-힣]/, name);
});

// Browser check, round 2: a wrong password in the backup dialog was "원인 미확인" in 기록 (the record has no subject).
test('a wrong administrator password in the backup dialog has its own reason in 기록', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const ko = (await import('../admin/i18n/ko.js')).default, en = (await import('../admin/i18n/en.js')).default;
  const entry = auditEntry({ id: 7, created_at: Date.now(), event: 'backup_reauthentication_failed', actor: 'u1', subject: '' }, new Map([['u1', { id: 'u1', username: 'owner' }]]), new Map());
  assert.equal(entry.failure, true); assert.equal(entry.actor, 'owner');
  assert.equal(causeCell(entry), '관리자 비밀번호가 맞지 않았어요'); assert.notEqual(causeCell(entry), ko['labels.108']);
  assert.equal(en['timeline.backupPasswordWrong'], 'The administrator password was wrong');
});

test('a Console that the server closed after an hour without input, or because Proxmox fell silent, says so in 기록; the other ends stay as they were', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const en = (await import('../admin/i18n/en.js')).default, desktops = new Map([['pve-101', { id: 'pve-101', name: '사무실 VM' }]]);
  const row = code => auditEntry({ id: 40, created_at: Date.now(), event: 'console_ended', actor: 'u1', subject: JSON.stringify({ desktopId: 'pve-101', consoleSessionId: 'c1', code, trigger: 'input_deadline', phase: 'active' }) }, new Map([['u1', { id: 'u1', username: 'owner' }]]), desktops);
  const idle = row('console_idle');
  assert.deepEqual([idle.title, idle.actor, idle.desktopId, idle.failure, idle.code], ['Console 연결 종료', 'owner', 'pve-101', false, 'console_idle']);
  assert.equal(causeCell(idle), '한 시간 동안 입력이 없어 닫음'); assert.equal(en['timeline.consoleIdle'], 'Closed after an hour without input');
  const silent = row('console_proxmox_silent');
  assert.deepEqual([silent.failure, silent.code, causeCell(silent)], [false, 'console_proxmox_silent', 'Proxmox가 30초 넘게 응답하지 않아 닫음']);
  const plain = row('console_transport_closed'); assert.deepEqual([plain.detail, plain.code], [[], undefined]);
});

test('what became of the app and Host records is a failure with its reason in 기록, by the server', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const ko = (await import('../admin/i18n/ko.js')).default;
  const row = (event, subject) => auditEntry({ id: 9, created_at: Date.now(), event, actor: 'server', subject }, new Map(), new Map());
  for (const [event, subject, key] of [['records_file_replaced', '11', 'timeline.recordsFileReplaced'], ['records_file_unavailable', 'EACCES', 'timeline.recordsFileUnavailable'], ['records_disk_low', '1073741824', 'timeline.recordsDiskLow'],
    ['records_file_damaged', '11', 'timeline.recordsFileDamaged'], ['records_move_failed', '13', 'timeline.recordsMoveFailed']]) {
    const entry = row(event, subject);
    assert.deepEqual([entry.failure, entry.actor, causeCell(entry)], [true, '서버', ko[key]], event);
    assert.notEqual(causeCell(entry), ko['labels.108']);
  }
});

test('an unknown event still shows its code rather than nothing', () => {
  assert.equal(eventLabel('some_future_event'), 'some_future_event');
});

test('a PC wake that sent nothing says why in 기록, not "원인 미확인"', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const ko = (await import('../admin/i18n/ko.js')).default;
  const desktops = new Map([['pc-fixture', { id: 'pc-fixture', name: 'PC' }]]);
  const entry = auditEntry({ id: 8, created_at: Date.now(), event: 'pc_wake_failed', actor: 'u1', subject: 'pc-fixture:EPERM' }, new Map([['u1', { id: 'u1', username: 'owner' }]]), desktops);
  assert.equal(entry.failure, true); assert.equal(entry.desktopId, 'pc-fixture'); assert.equal(entry.code, 'EPERM');
  assert.equal(causeCell(entry), '켜기 신호를 보내지 못함 (시스템 오류 EPERM)'); assert.notEqual(causeCell(entry), ko['labels.108']);
  const unknown = auditEntry({ id: 9, created_at: Date.now(), event: 'pc_wake_failed', actor: 'u1', subject: 'pc-fixture:unknown' }, new Map(), desktops);
  assert.equal(causeCell(unknown), '켜기 신호를 보내지 못함 (이유 모름)');
  // A Docker broker on a bridge network refuses before sending (pc-power.mjs dockerWakeBlock).
  const docker = auditEntry({ id: 10, created_at: Date.now(), event: 'pc_wake_failed', actor: 'u1', subject: 'pc-fixture:NO_LAN_SENDER' }, new Map(), desktops);
  assert.equal(causeCell(docker), '켜기 신호를 보내지 못함 (Docker 서버는 PC 네트워크로 보낼 수 없음)');
  // wake-relay-v1: a Host on the PC's network was asked and did not answer, or could not send.
  const silent = auditEntry({ id: 11, created_at: Date.now(), event: 'pc_wake_failed', actor: 'u1', subject: 'pc-fixture:RELAY_NO_ANSWER' }, new Map(), desktops);
  assert.equal(causeCell(silent), '켜기 신호를 보내지 못함 (같은 네트워크의 Host가 답하지 않음)');
  const unsent = auditEntry({ id: 12, created_at: Date.now(), event: 'pc_wake_failed', actor: 'u1', subject: 'pc-fixture:RELAY_SEND_FAILED' }, new Map(), desktops);
  assert.equal(causeCell(unsent), '켜기 신호를 보내지 못함 (같은 네트워크의 Host가 보내지 못함: send_failed)');
});

test('a PC wake that a Host sent names the desktop of that Host in 기록', async () => {
  const { auditEntry } = await import('../admin/js/timeline.js');
  const desktops = new Map([['pc-fixture', { id: 'pc-fixture', name: 'PC' }], ['pve-101', { id: 'pve-101', name: '사무실 VM' }]]);
  const relayed = auditEntry({ id: 13, created_at: Date.now(), event: 'pc_wake_sent', actor: 'u1', subject: 'pc-fixture:host:pve-101' }, new Map(), desktops);
  assert.equal(relayed.desktopId, 'pc-fixture'); assert.ok(relayed.detail.includes('사무실 VM의 Host가 보냄'), JSON.stringify(relayed.detail));
  // The server's own send has no such line, and neither has a Host that is no longer listed.
  const own = auditEntry({ id: 14, created_at: Date.now(), event: 'pc_wake_sent', actor: 'u1', subject: 'pc-fixture' }, new Map(), desktops);
  assert.ok(!own.detail.some(line => line.includes('Host가 보냄')), JSON.stringify(own.detail));
  const gone = auditEntry({ id: 15, created_at: Date.now(), event: 'pc_wake_sent', actor: 'u1', subject: 'pc-fixture:host:pve-999' }, new Map(), desktops);
  assert.equal(gone.desktopId, 'pc-fixture'); assert.ok(!gone.detail.some(line => line.includes('Host가 보냄')), JSON.stringify(gone.detail));
});

test('a 절전하지 않기 that did not change says which way it was asked and why', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const desktops = new Map([['pc-fixture', { id: 'pc-fixture', name: 'PC' }]]);
  const row = (id, subject) => auditEntry({ id, created_at: Date.now(), event: 'pc_awake_failed', actor: 'u1', subject }, new Map(), desktops);
  const silent = row(20, 'pc-fixture:on:no_answer');
  assert.equal(silent.failure, true); assert.equal(silent.desktopId, 'pc-fixture'); assert.equal(silent.code, 'no_answer');
  assert.deepEqual(silent.detail, ['켜려 함']); assert.equal(causeCell(silent), 'PC가 답하지 않음');
  const refused = row(21, 'pc-fixture:off:request_failed');
  assert.deepEqual(refused.detail, ['끄려 함']); assert.equal(causeCell(refused), 'Windows가 요청을 받지 않음');
  assert.equal(causeCell(row(22, 'pc-fixture:on:save_failed')), 'PC가 선택을 저장하지 못함');
  assert.equal(causeCell(row(23, 'pc-fixture:on:unknown')), '이유 모름');
  // A subject that is not of this shape adds nothing.
  const odd = row(24, 'pc-fixture:sideways:no_answer');
  assert.deepEqual(odd.detail, []); assert.equal(odd.code, undefined);
});

test('a PC that did not carry out what its Windows took says which request it was, and why it may be, in 기록', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const desktops = new Map([['pc-fixture', { id: 'pc-fixture', name: 'PC' }]]);
  const row = (id, subject) => auditEntry({ id, created_at: Date.now(), event: 'pc_power_timeout', actor: 'u1', subject }, new Map([['u1', { id: 'u1', username: 'owner' }]]), desktops);
  const restart = row(30, 'pc-fixture:reboot');
  assert.deepEqual([restart.failure, restart.desktopId, restart.actor, restart.title, restart.detail], [true, 'pc-fixture', 'owner', 'PC가 꺼지지 않음', ['다시 시작']]);
  assert.equal(causeCell(restart), 'Windows가 요청을 받고도 끝나지 않음 (저장을 묻는 프로그램이 있거나 Windows가 멈췄을 수 있음)');
  assert.deepEqual(row(31, 'pc-fixture:shutdown').detail, ['정상 종료']);
  // A subject that is not of this shape adds nothing.
  const odd = row(32, 'pc-fixture:sideways');
  assert.deepEqual([odd.detail, odd.code], [[], undefined]);
});
