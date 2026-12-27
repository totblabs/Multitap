// 홈, 데스크톱 and 업데이트, each with the answers the real server gives:
// a desktop's state follows the Host list the console keeps reading (and the inventory is read again when the
// two differ), the bulk Host update counts only the desktops it offered, a failed remote update is over once
// the Host runs its target version, and the 업데이트 page neither jumps nor shows the restart twice.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin, iso, registerFixtureDesktops } from './admin-ui-harness.mjs';

const user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const inventoryReads = f => f.requests.filter(url => url === '/api/v1/admin/inventory').length;

test('a desktop turns 접속 가능 by itself when its Host answers, and the inventory is read again once per difference, never under an open form', async t => {
  t.mock.timers.enable({ apis: ['setInterval', 'Date'], now: Date.now() });
  const vm = connected => ({ id: 'pve-101', kind: 'vm', name: '디자인 1', pve_vmid: 101, pve_node: 'pve1', pve_available: 1, pve_power_status: 'running', host: connected ? { connected: true, version: '1.0.43', lastSeenAt: iso(0) } : { connected: false }, connectionModes: { stream: connected } });
  const row = connected => ({ desktopId: 'pve-101', hostId: '00000000-0000-4000-8000-000000000001', hostname: 'WIN11-DESIGN', version: '1.0.43', connected, enrolledAt: iso(-60000), lastSeenAt: connected ? iso(0) : null, diagnostics: null });
  // Right after an approval: the desktop is registered, its Host has not connected yet (it asks every 3 s).
  const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true, state: 'ok' }, desktops: [vm(false)], hostUpdates: { latest: null, desktops: {} } };
  const monitor = { hosts: [row(false)] };
  const f = await loadAdmin(t, 'f1-follow-hosts', user, inventory, { monitor });
  const unreachable = () => f.content.querySelector('[data-todo=unreachable]');
  // The polling interval reads the Host list again once its last answer is older than 9 s.
  const poll = async () => { t.mock.timers.tick(10000); await f.settle(); };
  assert.ok(unreachable(), 'not connected yet: nobody can reach it'); assert.equal(inventoryReads(f), 1);
  // The Host connects. The Host list says so; this fixture's inventory still says what it said.
  monitor.hosts = [row(true)]; await poll();
  assert.equal(unreachable(), null, 'the polled Host list decides, not the inventory read at the approval');
  assert.equal(inventoryReads(f), 2, 'the difference makes the console read the inventory again');
  await poll(); assert.equal(inventoryReads(f), 2, 'the same difference is not read for again');
  f.navigate('desktops'); await f.settle();
  assert.ok(f.content.querySelector('[data-status=ok]'), 'the list says 접속 가능 too'); assert.equal(f.content.querySelector('[data-status=bad]'), null);
  // It goes away again: 접속 불가 without a manual 새로고침.
  f.navigate('overview'); await f.settle();
  monitor.hosts = [row(false)]; await poll();
  assert.ok(unreachable()); const afterGone = inventoryReads(f);
  // Under an open form nothing is read again; the state still follows the list. Closing the form lets it be read.
  f.dialog.showModal(); monitor.hosts = [row(true)]; await poll();
  assert.equal(unreachable(), null); assert.equal(inventoryReads(f), afterGone, 'no inventory read under an open form');
  f.dialog.close(); await poll(); assert.equal(inventoryReads(f), afterGone + 1);
});

// Windows shuts down: its Host leaves first, and Proxmox says off some seconds later (the server asks about that VM by itself, vm-state.mjs).
test('a desktop that was shut down turns 꺼짐 as soon as the server has seen it off, on 홈, in the sidebar and in the list', async t => {
  t.mock.timers.enable({ apis: ['setInterval', 'Date'], now: Date.now() });
  const vm = (connected, power) => ({ id: 'pve-101', kind: 'vm', name: '디자인 1', pve_vmid: 101, pve_node: 'pve1', pve_available: 1, pve_power_status: power, host: { connected, version: '1.0.43' }, connectionModes: { stream: connected } });
  const row = (connected, powerState) => ({ desktopId: 'pve-101', hostId: '00000000-0000-4000-8000-000000000001', hostname: 'WIN11-DESIGN', version: '1.0.43', connected, powerState, enrolledAt: iso(-60000), lastSeenAt: iso(0), diagnostics: null });
  const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true, state: 'ok' }, desktops: [vm(true, 'running')], hostUpdates: { latest: null, desktops: {} } };
  const monitor = { hosts: [row(true, 'running')] };
  // Each answer is a copy, as over the network: the page knows only what it has read.
  const f = await loadAdmin(t, 'f1-shut-down', user, inventory, { monitor, respond: url => url === '/api/v1/admin/inventory' ? { ok: true, status: 200, json: async () => structuredClone(inventory) } : null });
  const badge = () => { const node = document.querySelector('[data-nav-badge=home]'); return node.hidden ? '' : node.textContent; }, unreachable = () => !!f.content.querySelector('[data-todo=unreachable]');
  const poll = async () => { t.mock.timers.tick(10000); await f.settle(); };
  const now = (connected, power) => { monitor.hosts = [row(connected, power)]; inventory.desktops = [vm(connected, power)]; };
  assert.equal(badge(), '');
  now(false, 'running'); await poll();
  assert.equal(unreachable(), true, 'no Host, and Proxmox still says on'); assert.equal(badge(), '1');
  const reads = inventoryReads(f);
  now(false, 'stopped'); await poll();
  assert.equal(unreachable(), false, 'off is nothing to do'); assert.equal(badge(), '');
  assert.equal(inventoryReads(f), reads + 1); await poll(); assert.equal(inventoryReads(f), reads + 1, 'one read per change');
  // The other way round, on another page, where only the sidebar shows it.
  f.navigate('log'); await f.settle(); now(false, 'running'); await poll(); assert.equal(badge(), '1');
  now(false, 'stopped'); await poll(); assert.equal(badge(), '');
  f.navigate('desktops'); await f.settle(); const item = () => f.content.querySelector('.vm-list-item');
  assert.equal(item().getAttribute('data-status'), 'off');
  now(false, 'running'); await poll(); assert.equal(item().getAttribute('data-status'), 'bad');
  now(false, 'stopped'); await poll(); assert.equal(item().getAttribute('data-status'), 'off', 'the list follows without 새로고침');
});

test('a desktop without a Host whose power Proxmox did not tell is 확인 필요, not 접속 불가: it may simply be off', async t => {
  const vm = (vmid, power) => ({ id: 'pve-' + vmid, kind: 'vm', name: 'VM ' + vmid, pve_vmid: vmid, pve_node: 'pve1', pve_available: 1, pve_power_status: power, host: { connected: false, version: '1.0.43' } });
  const inventory = { users: [user], assignments: [{ username: user.username, desktop_id: 'pve-101' }], audit: [], proxmox: { configured: true, state: 'ok' }, desktops: [vm(101, 'unknown'), vm(102, 'running'), vm(103, 'stopped')], hostUpdates: { latest: null, desktops: {} } };
  registerFixtureDesktops(inventory);
  const f = await loadAdmin(t, 'f1-power-unknown', user, inventory);
  const group = key => f.content.querySelector(`[data-todo=${key}]`), names = key => [...group(key).querySelectorAll('.todo-row strong')].map(node => node.textContent);
  assert.equal(group('unreachable').querySelector('.todo-title').textContent, '접속할 수 없는 데스크톱 1대'); assert.deepEqual(names('unreachable'), ['VM 102']);
  assert.equal(group('check').querySelector('.todo-title').textContent, '확인이 필요한 데스크톱 1대'); assert.deepEqual(names('check'), ['VM 101']);
  assert.ok(group('check').querySelector('.todo-row small').textContent.startsWith('전원 상태를 확인하지 못했어요'));
  assert.equal(group('check').querySelectorAll('.todo-row button').length, 0, 'no 다시 시작 for a VM that may be off');
  // The list: after the problems, before the rest, with its own word, number and condition.
  f.navigate('desktops'); await f.settle();
  assert.deepEqual([...f.content.querySelectorAll('.vm-list-item')].map(node => [node.getAttribute('data-focus'), node.getAttribute('data-status'), node.closest('tr').querySelector('.state-dot').textContent, node.closest('td').querySelector('.vm-list-why')?.textContent ?? '']),
    [['vm-pick-pve-102', 'bad', '접속 불가', '응답 없음'], ['vm-pick-pve-101', 'check', '확인 필요', '전원 상태를 확인하지 못했어요'], ['vm-pick-pve-103', 'off', '꺼짐', '']]);
  assert.equal(f.content.querySelector('.list-count>span').textContent, '총 3대 · 접속 불가 1 · 확인 필요 1 · 접속 중 0 · 접속 가능 0 · 꺼짐 1');
  const state = f.content.querySelector('select[data-focus=desktops-state]');
  assert.deepEqual([...state.querySelectorAll('option')].map(node => node.textContent), ['전체 3', '접속 불가 1', '확인 필요 1', '접속 중 0', '접속 가능 0', '꺼짐 1']);
  f.change(state, 'check'); f.click(f.content, '조회'); await f.settle();
  assert.deepEqual([...f.content.querySelectorAll('.vm-list-item')].map(node => node.getAttribute('data-focus')), ['vm-pick-pve-101']);
  // Its window says so in one line, and offers every power action without choosing one.
  f.pickVm('pve-101'); await f.settle();
  assert.equal(f.content.querySelector('.dt-alert').textContent, '지금 접속할 수 없어요' + 'Proxmox에서 전원 상태를 확인하지 못했어요.');
  assert.equal(f.content.querySelector('.state-fact .state-dot').className, 'state-dot is-amber');
  assert.equal(f.content.querySelectorAll('.win-foot .primary').length, 0);
});

test('a VM that is gone from Proxmox, or whose number another VM has, is not described as a Windows that hangs: 접속 불가 with that reason and what to do', async t => {
  const vm = (vmid, reason, extra) => ({ id: 'pve-' + vmid, kind: 'vm', name: '데스크톱 ' + vmid, pve_vmid: vmid, pve_node: 'pve1', pve_available: 1, pve_power_status: 'unknown', pve_power_error: reason, host: { connected: false, version: '1.0.43' }, ...extra });
  const inventory = { users: [user], assignments: [{ username: user.username, desktop_id: 'pve-101' }], audit: [], proxmox: { configured: true, state: 'ok' }, hostUpdates: { latest: null, desktops: {} },
    desktops: [vm(101, 'proxmox_vm_not_found'), vm(102, 'proxmox_machine_uuid_mismatch', { pve_available: 0 }), vm(103, 'proxmox_permission_denied'), vm(104, 'proxmox_request_failed', { host: { connected: true, version: '1.0.43' } })] };
  registerFixtureDesktops(inventory);
  const f = await loadAdmin(t, 'f1-vm-gone', user, inventory);
  const rows = key => [...f.content.querySelectorAll(`[data-todo=${key}] .todo-row`)].map(row => [row.querySelector('strong').textContent, row.querySelector('small').textContent, [...row.querySelectorAll('button')].length]);
  assert.deepEqual(rows('unreachable'), [['데스크톱 101', 'Proxmox에서 VM을 찾지 못했어요 · owner', 0], ['데스크톱 102', 'VM 번호를 다른 VM이 쓰고 있어요', 0]], 'no 다시 시작 for a VM that is not there');
  assert.deepEqual(rows('check'), [['데스크톱 103', '전원 상태를 확인하지 못했어요', 0]]);
  f.navigate('desktops'); await f.settle();
  assert.deepEqual([...f.content.querySelectorAll('.vm-list-item')].map(node => [node.getAttribute('data-focus'), node.getAttribute('data-status'), node.closest('td').querySelector('.vm-list-why')?.textContent ?? '']),
    [['vm-pick-pve-101', 'bad', 'Proxmox에서 VM을 찾지 못했어요'], ['vm-pick-pve-102', 'bad', 'VM 번호를 다른 VM이 쓰고 있어요'], ['vm-pick-pve-103', 'check', '전원 상태를 확인하지 못했어요'], ['vm-pick-pve-104', 'ok', '']], 'a Host that answers is what counts');
  const open = async id => { f.pickVm(id); await f.settle(); return { alert: f.content.querySelector('.dt-alert')?.textContent, buttons: [...f.content.querySelectorAll('.win-foot button, .win-foot a')].map(node => node.textContent), main: f.content.querySelectorAll('.win-foot .primary').length }; };
  // Its window: the reason, and only what can be done with such a desktop. No power, no Console, no Windows that may hang.
  const missing = await open('pve-101');
  assert.equal(missing.alert, '지금 접속할 수 없어요' + 'Proxmox에서 이 VM을 찾지 못했어요. 지웠거나 템플릿으로 바꿨다면 이 데스크톱도 삭제하세요.');
  assert.deepEqual(missing.buttons, ['삭제', '표시 정보 수정', '닫기']); assert.equal(missing.main, 0);
  const replaced = await open('pve-102');
  assert.equal(replaced.alert, '지금 접속할 수 없어요' + 'Proxmox에서 VM 102번은 이제 다른 VM이에요. 등록한 VM을 지웠다면 이 데스크톱도 삭제하세요.');
  assert.deepEqual(replaced.buttons, ['삭제', '표시 정보 수정', '닫기']);
  // A reason that says nothing about the VM itself stands after what it kept the server from knowing.
  const unread = await open('pve-103');
  assert.equal(unread.alert, '지금 접속할 수 없어요' + 'Proxmox에서 전원 상태를 확인하지 못했어요. Proxmox 토큰 또는 접근 권한을 확인하세요.');
  assert.deepEqual(unread.buttons, ['삭제', '표시 정보 수정', '켜기', '다시 시작', '끄기', '닫기']);
  assert.equal((await open('pve-104')).alert, undefined);
});

const hostView = extra => ({ protocol: 'host-update-v1', minimumVersion: '0.2.59', connected: true, supported: true, version: '0.2.59', latestVersion: '0.2.60', newer: true, available: true, sessionActive: false, operation: null, ...extra });
const hostVm = (vmid, name, version = '0.2.59') => ({ id: 'pve-' + vmid, name, kind: 'vm', pve_vmid: vmid, pve_available: 1, pve_node: 'fixture', pve_power_status: 'running', host: { connected: true, version } });
const latest = { version: '0.2.60', filename: 'Multitap-Host-0.2.60-windows-x64.exe', size: 17000000, sha256: 'a'.repeat(64), changelog: '안정성 개선' };
const failed = (targetVersion, code = 'driver_install_required') => ({ id: 'a7b3a1f4-5f5a-4bb1-8f0a-2e0f1b7c9d10', status: 'failed', code, fromVersion: '0.2.59', targetVersion, progress: null, rebootRequired: false, disconnectSessions: false, submittedAt: '2026-11-12T00:00:00.000Z', checkedAt: '2026-11-12T00:00:00.000Z' });

test('the bulk Host update leaves out of its count the desktops it never offered: the server answers a row for every registered desktop', async t => {
  const fleet = () => { const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true },
    desktops: [hostVm(149, 'TESTER'), hostVm(150, 'SECOND'), hostVm(151, 'CURRENT', '0.2.60'), hostVm(152, 'ALSO-CURRENT', '0.2.60')],
    hostUpdates: { latest, desktops: { 'pve-149': hostView(), 'pve-150': hostView(), 'pve-151': hostView({ version: '0.2.60', newer: false, available: false }), 'pve-152': hostView({ version: '0.2.60', newer: false, available: false }) } } };
    registerFixtureDesktops(inventory); return inventory; };
  const submit = async f => { await document.querySelector('#modal-form').onsubmit({ preventDefault() {} }); await f.settle(); };
  // Both offered desktops start; the two that already run the latest Host are in the answer, not in the words.
  const all = await loadAdmin(t, 'f1-bulk-all', user, fleet());
  all.navigate('updates'); await all.settle(); all.click(all.content, '2대 모두 업데이트'); await all.settle(); await submit(all);
  assert.deepEqual(all.writes.filter(write => write.path.endsWith('/host-updates/all')).map(write => write.data), [{ version: '0.2.60' }]);
  assert.equal(document.querySelector('#notice .notice-text').textContent, 'Host 0.2.60 업데이트를 2대에 요청했어요.');
  assert.equal(all.content.querySelector('.host-batch-summary').textContent.includes('대상 아님'), false);
  assert.equal(all.content.querySelectorAll('.host-batch tbody tr').length, 2);
  // One of the offered desktops cannot start after all: that one is counted.
  const inventory = fleet(), one = await loadAdmin(t, 'f1-bulk-one-left', user, inventory);
  one.navigate('updates'); await one.settle(); one.click(one.content, '2대 모두 업데이트'); await one.settle();
  inventory.hostUpdates.desktops['pve-150'] = hostView({ available: false, operation: { ...failed('0.2.60'), status: 'downloading', progress: 10 } });
  await submit(one);
  assert.equal(document.querySelector('#notice .notice-text').textContent, 'Host 0.2.60 업데이트를 1대에 요청했어요. 1대는 대상이 아니거나 이미 진행 중이에요.');
  assert.ok(one.content.querySelector('.host-batch-summary').textContent.endsWith(' · 대상 아님 1대'));
});

test('a remote update that failed is over once the Host runs the target version; one waiting desktop is not "all"', async t => {
  const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true },
    // FIXED was updated by hand after the failure, as its text asked; STILL-OLD was not.
    desktops: [hostVm(149, 'FIXED', '0.2.60'), hostVm(150, 'STILL-OLD')],
    hostUpdates: { latest, desktops: { 'pve-149': hostView({ version: '0.2.60', newer: false, available: false, operation: failed('0.2.60') }), 'pve-150': hostView({ operation: failed('0.2.60') }) } } };
  registerFixtureDesktops(inventory);
  const f = await loadAdmin(t, 'f1-failed-then-fixed', user, inventory);
  f.navigate('desktops'); await f.settle();
  f.pickVm('pve-149'); await f.settle();
  assert.equal(f.content.querySelector('[data-problem="host-update"]'), null, 'no failure line for a Host that runs the target version');
  assert.equal(f.content.querySelector('#detail .host-cell').textContent.includes('업데이트 실패'), false);
  f.navigate('desktops'); await f.settle(); f.pickVm('pve-150'); await f.settle();
  assert.ok(f.content.querySelector('[data-problem="host-update"]'), 'a Host still on the old version keeps its failure and 다시 시도');
  f.navigate('updates'); await f.settle();
  const rows = [...f.content.querySelectorAll('.settings-updates .row-line')].map(node => node.textContent);
  assert.equal(rows.filter(text => text.includes('지난 업데이트 실패')).length, 1); assert.ok(rows.some(text => text.includes('STILL-OLD · 지난 업데이트 실패')));
  assert.ok(f.find(f.content, 'button', '1대 업데이트'), 'one desktop: 1대 업데이트'); assert.equal(f.find(f.content, 'button', '1대 모두 업데이트'), undefined);
});

test('지금 업데이트(연결 끊김) says the update was requested, though the server answers "waiting" while the Host ends the session', async t => {
  const fleet = () => { const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true }, desktops: [hostVm(150, 'BUSY')], hostUpdates: { latest, desktops: { 'pve-150': hostView({ sessionActive: true }) } } }; registerFixtureDesktops(inventory); return inventory; };
  // host-update.mjs request(): the session's stop is still pending, so the operation is 'waiting' either way.
  const respond = url => url.endsWith('/desktops/pve-150/host-update') ? { ok: true, status: 202, json: async () => ({ hostUpdate: hostView({ available: false, operation: { ...failed('0.2.60', ''), status: 'waiting' } }) }) } : null;
  const open = async suffix => { const f = await loadAdmin(t, suffix, user, fleet(), { respond }); f.navigate('desktops'); await f.settle(); f.pickVm('pve-150'); await f.settle(); f.click(f.content.querySelector('#detail'), 'Host 업데이트'); await f.settle(); return f; };
  const now = await open('f1-toast-now');
  now.click(now.dialog, '지금 업데이트(연결 끊김)'); await now.settle();
  assert.deepEqual(now.writes.filter(write => write.path.endsWith('/host-update')).map(write => write.data), [{ version: '0.2.60', disconnectSessions: true }]);
  assert.equal(document.querySelector('#notice .notice-text').textContent, 'BUSY: Host 0.2.60 업데이트를 요청했어요. 진행 상태가 표시돼요.');
  const later = await open('f1-toast-later');
  await document.querySelector('#modal-form').onsubmit({ preventDefault() {} }); await later.settle();
  assert.deepEqual(later.writes.filter(write => write.path.endsWith('/host-update')).map(write => write.data), [{ version: '0.2.60', disconnectSessions: false }]);
  assert.equal(document.querySelector('#notice .notice-text').textContent, 'BUSY: 연결이 끝나면 Host 0.2.60 업데이트를 시작해요.');
});

const serverInfo = (update, version = '0.8.1', kind = 'systemd') => ({ ok: true, status: 200, json: async () => ({ service: 'multitap-broker', version, deployment: { kind, configured: true }, update, checkedAt: new Date().toISOString() }) });
const emptyInventory = () => ({ users: [user], desktops: [], assignments: [], audit: [], proxmox: { configured: true } });

test('업데이트: a failed check is 확인 실패 on every install, and a running check does not ask for the button it disabled', async t => {
  const page = async (suffix, update, kind) => { const f = await loadAdmin(t, suffix, user, emptyInventory(), { deploymentKind: kind, respond: async url => url.endsWith('/server-info') ? serverInfo(update, '0.8.1', kind) : null });
    t.mock.timers.enable({ apis: ['setTimeout'] }); f.navigate('updates'); await f.settle(); t.mock.timers.reset(); return f.content.querySelector('.server-release').textContent; };
  // systemd: the updater could not read the feed (no release, no operation).
  const check = await page('f1-check-failed', { state: 'failed', feedConfigured: true, applySupported: true, errorCode: 'update_download_failed' }, 'systemd');
  assert.ok(check.includes('확인 실패')); assert.equal(check.includes('업데이트 실패'), false); assert.ok(check.includes('새 버전을 확인하지 못했어요'));
  // An update that did not finish stays 업데이트 실패.
  const apply = await page('f1-apply-failed', { state: 'failed', feedConfigured: true, applySupported: true, errorCode: 'update_disk_space', releaseId: 'a'.repeat(64), latest: { version: '0.8.2', releasedAt: '2026-11-11T03:00:00.000Z', changelog: 'x' } }, 'systemd');
  assert.ok(apply.includes('업데이트 실패'));
  // Docker, the first check still running.
  const checking = await page('f1-checking', { state: 'checking', feedConfigured: true, applySupported: false, channel: 'docker-release-feed', currentVersion: '0.8.1' }, 'docker');
  assert.ok(checking.includes('업데이트 확인 중')); assert.equal(checking.includes('업데이트 확인을 눌러'), false);
});

test('업데이트: while the server restarts the page keeps its shape and tells the restart once, as progress', async t => {
  const releaseId = 'a'.repeat(64), update = { state: 'available', feedConfigured: true, applySupported: true, releaseId, currentVersion: '0.8.1', latest: { version: '0.8.2', releasedAt: '2026-11-11T03:00:00.000Z', changelog: '변경' } };
  let down = false, reads = 0;
  const f = await loadAdmin(t, 'f1-restart', user, emptyInventory(), { deploymentKind: 'systemd', respond: async url => {
    if (url.endsWith('/server-info')) { reads++; if (down) throw new TypeError('Failed to fetch'); return serverInfo(update); }
    // As the updater answers: accepted, and for a moment its state is still 'available'.
    if (url.endsWith('/server-update/apply')) return { ok: true, status: 202, json: async () => ({ accepted: true, operationId: 'op' }) };
    return null;
  } });
  f.navigate('updates'); await f.settle();
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const foot = () => f.content.querySelector('.server-current .panel-foot'), progress = () => f.content.querySelector('.server-release .progress-block p')?.textContent ?? null;
  f.click(f.content, '업데이트'); await f.settle(); await document.querySelector('#modal-form').onsubmit({ preventDefault() {} }); await f.settle();
  // The first answer after the apply still says 'available': the page keeps following the update.
  assert.ok(progress(), 'still in progress though the updater has not changed its state yet'); assert.equal(foot(), null);
  const before = reads; t.mock.timers.tick(1500); await f.settle(); assert.ok(reads > before, 'it keeps asking');
  update.state = 'restarting'; t.mock.timers.tick(1500); await f.settle();
  assert.equal(progress(), '서버 다시 시작 중'); assert.equal(foot(), null);
  // The server is away: one sentence, in the progress, and no line added under 현재 서버.
  down = true; t.mock.timers.tick(1500); await f.settle();
  const sentence = '서버가 다시 시작되는 동안 연결을 확인하고 있어요.';
  assert.equal(progress(), sentence); assert.equal(foot(), null); assert.equal(f.content.textContent.split(sentence).length - 1, 1);
  t.mock.timers.tick(1500); await f.settle(); assert.equal(progress(), sentence); assert.equal(foot(), null);
  // Back with the new state: the progress follows it again.
  down = false; update.state = 'health_check'; t.mock.timers.tick(1500); await f.settle();
  assert.equal(progress(), '상태 확인 중'); assert.equal(foot(), null);
});
