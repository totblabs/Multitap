// 업데이트 › Host 자동 업데이트 (host-auto-update-v1): the switch, the one line that says where it stands, and its records.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin, registerFixtureDesktops } from './admin-ui-harness.mjs';

const user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const view = extra => ({ protocol: 'host-update-v1', minimumVersion: '0.2.59', connected: true, supported: true, version: '0.2.59', latestVersion: '0.2.60', newer: true, available: true, sessionActive: false, operation: null, ...extra });
const vm = (vmid, name) => ({ id: 'pve-' + vmid, name, kind: 'vm', pve_vmid: vmid, pve_available: 1, pve_node: 'fixture', pve_power_status: 'running', host: { connected: true, version: '0.2.59' } });
const off = { protocol: 'host-auto-update-v1', enabled: false, state: 'off' };
const on = extra => ({ protocol: 'host-auto-update-v1', enabled: true, idleMs: 600000, settleMs: 120000, state: 'waiting', version: '0.2.60', remaining: 2, needsPerson: 0, updating: 0, inUse: 0, first: null, failed: [], localPcs: 0, ...extra });
const fixture = auto => {
  const inventory = { users: [user], assignments: [], audit: [], proxmox: { configured: true }, desktops: [vm(149, 'TESTER'), vm(150, 'BUSY')],
    hostUpdates: { latest: { version: '0.2.60', filename: 'Multitap-Host-0.2.60-windows-x64.exe', size: 17000000, sha256: 'a'.repeat(64), changelog: '' }, desktops: { 'pve-149': view(), 'pve-150': view({ sessionActive: true }) }, ...(auto ? { auto } : {}) } };
  registerFixtureDesktops(inventory);
  return inventory;
};
const autoRow = content => [...content.querySelectorAll('.settings-updates .row-line')].find(node => node.querySelector('strong').textContent === 'Host 자동 업데이트');

test('업데이트 has the switch, off at first with what it would do; turning it on asks the server once and shows where it stands', async t => {
  const inventory = fixture(off);
  let answer = on({ localPcs: 1 });
  const f = await loadAdmin(t, 'host-auto-update-ui', user, inventory, { respond: (url, options) => url.endsWith('/host-updates/auto') && options.method === 'PUT' ? { ok: true, status: 200, json: async () => answer } : null });
  f.navigate('updates'); await f.settle();
  let row = autoRow(f.content);
  assert.ok(row, 'the row is on the page');
  assert.equal(row.querySelector('small').textContent, '켜 두면 새 Host가 나올 때 쓰지 않는 VM부터 서버가 올려요. 한 대를 먼저 올려 보고 나머지를 올리며, 연결은 끊지 않아요.');
  let input = row.querySelector('input[data-host-auto-update]');
  assert.equal(input.getAttribute('role'), 'switch'); assert.equal(input.getAttribute('aria-label'), 'Host 자동 업데이트'); assert.notEqual(input.checked, true); assert.equal(input.hasAttribute('checked'), false);
  assert.equal(f.writes.some(value => value.path.endsWith('/host-updates/auto')), false, 'looking at the page asks nothing');
  f.change(input, true); await f.settle();
  assert.deepEqual(f.writes.filter(value => value.path.endsWith('/host-updates/auto')).map(value => value.data), [{ enabled: true }]);
  row = autoRow(f.content); input = row.querySelector('input[data-host-auto-update]');
  assert.equal(input.checked, true);
  assert.equal(row.querySelector('small').textContent, '켜짐 · 2대 남음. 10분 동안 쓰지 않은 VM부터 올려요. 로컬 PC 1대는 직접 올려요.');
  // Off again: the same single request with the other value.
  answer = off;
  f.change(input, false); await f.settle();
  assert.deepEqual(f.writes.filter(value => value.path.endsWith('/host-updates/auto')).map(value => value.data), [{ enabled: true }, { enabled: false }]);
  assert.equal(autoRow(f.content).querySelector('input[data-host-auto-update]').hasAttribute('checked'), false);
});

test('a server that refuses leaves the switch as it was and says why', async t => {
  const f = await loadAdmin(t, 'host-auto-update-refused', user, fixture(off), { respond: (url, options) => url.endsWith('/host-updates/auto') && options.method === 'PUT' ? { ok: false, status: 503, json: async () => ({ error: { code: 'host_update_unavailable', message: 'host_update_unavailable' } }) } : null });
  f.navigate('updates'); await f.settle();
  f.change(autoRow(f.content).querySelector('input[data-host-auto-update]'), true); await f.settle();
  assert.equal(autoRow(f.content).querySelector('input[data-host-auto-update]').hasAttribute('checked'), false);
  assert.ok(f.window.document.querySelector('#notice .notice-text')?.textContent, 'the refusal is said');
});

test('an older server behind this page has no such row', async t => {
  const f = await loadAdmin(t, 'host-auto-update-absent', user, fixture(null));
  f.navigate('updates'); await f.settle();
  assert.ok(f.content.querySelector('.settings-updates')); assert.equal(autoRow(f.content), undefined);
});

test('each state has one plain line, in Korean and in English', async () => {
  const { hostAutoText } = await import('../admin/js/system.js');
  const names = { 'pve-149': 'TESTER' }, nameOf = id => names[id];
  const line = extra => hostAutoText(on(extra), nameOf);
  assert.equal(hostAutoText(off, nameOf), '켜 두면 새 Host가 나올 때 쓰지 않는 VM부터 서버가 올려요. 한 대를 먼저 올려 보고 나머지를 올리며, 연결은 끊지 않아요.');
  assert.equal(hostAutoText(undefined, nameOf), hostAutoText(off, nameOf));
  assert.equal(line({ state: 'starting' }), '확인하고 있어요.');
  assert.equal(line({ state: 'none' }), '게시된 Host 설치 파일이 없어요');
  assert.equal(line({ state: 'current', remaining: 0 }), '켜짐 · 올릴 VM이 없어요.');
  assert.equal(line({ state: 'waiting', remaining: 3 }), '켜짐 · 3대 남음. 10분 동안 쓰지 않은 VM부터 올려요.');
  assert.equal(line({ state: 'first', first: 'pve-149', updating: 1 }), '한 대를 먼저 올리는 중이에요: TESTER');
  assert.equal(line({ state: 'checking', first: 'pve-149' }), '먼저 올린 데스크톱이 2분 동안 잘 도는지 보고 나머지를 올려요: TESTER');
  assert.equal(line({ state: 'checking' }), '새 Host가 잘 도는지 2분 동안 본 뒤 나머지를 올려요.');
  assert.equal(line({ state: 'updating', updating: 3, remaining: 7 }), '3대 올리는 중 · 7대 남음');
  assert.equal(line({ state: 'stopped', failed: [{ desktopId: 'pve-149', code: 'install_failed' }], needsPerson: 1 }), '멈췄어요: TESTER에서 실패했어요. 확인한 뒤 껐다 켜면 나머지를 이어서 올려요.');
  // The desktop that stopped it is named, not one that failed after the stop.
  assert.equal(line({ state: 'stopped', stoppedBy: { desktopId: 'pve-149', code: 'install_failed' }, failed: [{ desktopId: 'pve-149', code: 'install_failed' }, { desktopId: 'pve-150', code: 'install_failed' }], offline: 3 }), '멈췄어요: TESTER에서 실패했어요. 확인한 뒤 껐다 켜면 나머지를 이어서 올려요.');
  // The last ones are under way: none is left.
  assert.equal(line({ state: 'updating', updating: 1, remaining: 0 }), '1대 올리는 중 · 0대 남음');
  // VMs whose Host is not connected: nothing is known of them yet.
  assert.equal(line({ state: 'current', remaining: 0, offline: 4 }), '켜짐 · 올릴 VM이 없어요. Host가 연결되지 않은 VM 4대는 연결되면 확인해요.');
  // A catalogue behind the version it was updating to.
  assert.equal(line({ state: 'behind', version: '0.2.59', remaining: undefined, offline: 2, localPcs: 1 }), '게시된 Host 0.2.59이 올리던 버전보다 낮아서 기다려요. 껐다 켜면 이 버전으로 올려요.');
  assert.equal(line({ state: 'behind', version: undefined }), '확인하고 있어요.');
  // A line never names nothing (a view without the desktop it is about).
  assert.equal(line({ state: 'first', first: null, updating: 1 }), '확인하고 있어요.');
  assert.equal(line({ state: 'stopped', failed: [] }), '멈췄어요. 확인한 뒤 껐다 켜면 나머지를 이어서 올려요.');
  for (const state of ['first', 'checking', 'stopped', 'updating', 'waiting', 'current', 'none', 'behind', 'starting']) assert.doesNotMatch(line({ state, first: null, failed: [], stoppedBy: null }), /null|undefined|NaN|\{/, state);
  // A desktop the page does not know by name is still named, by its id.
  assert.equal(line({ state: 'first', first: 'pve-777' }), '한 대를 먼저 올리는 중이에요: pve-777');
  assert.equal(line({ state: 'current', remaining: 0, needsPerson: 2, localPcs: 1 }), '켜짐 · 올릴 VM이 없어요. 자동으로 올리지 못한 2대는 직접 올려야 해요. 로컬 PC 1대는 직접 올려요.');
  const ko = (await import('../admin/i18n/ko.js')).default, en = (await import('../admin/i18n/en.js')).default;
  const ids = ['system.autoTitle', 'system.autoOff', 'system.autoStarting', 'system.autoCurrent', 'system.autoWaiting', 'system.autoFirst', 'system.autoChecking', 'system.autoCheckingAny', 'system.autoUpdating', 'system.autoStopped', 'system.autoStoppedAny', 'system.autoNeedsPerson', 'system.autoLocalPcs', 'system.autoOffline', 'system.autoBehind',
    'labels.eventNames.host_auto_update_on', 'labels.eventNames.host_auto_update_off', 'labels.eventNames.host_auto_update_stopped', 'timeline.autoUpdate'];
  for (const id of ids) { assert.equal(typeof ko[id], 'string', id); assert.ok(en[id], id); assert.doesNotMatch(JSON.stringify(en[id]), /[가-힣]/, id); }
  // The same placeholders in both languages.
  const holes = value => [...new Set(JSON.stringify(value).match(/\{[a-zA-Z]+\}/g) ?? [])].sort();
  for (const id of ids) for (const form of typeof en[id] === 'string' ? [en[id]] : [en[id].other]) assert.deepEqual(holes(form), holes(ko[id]), id);
  assert.deepEqual(Object.keys(en['system.autoWaiting']), ['one', 'other']); assert.equal(en['system.autoWaiting'].one, 'On · 1 left. A VM is updated once it has been unused for {minutes} min.');
});

test('기록: a request the server made itself says 자동 업데이트 under 서버, and a stop names its desktop and reason as a failure', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const desktops = new Map([['pve-149', { id: 'pve-149', name: 'TESTER' }]]);
  const asked = auditEntry({ id: 1, created_at: Date.now(), event: 'host_update_requested', actor: 'server', subject: 'pve-149:0.2.59>0.2.60:auto' }, new Map(), desktops);
  assert.deepEqual({ title: asked.title, actor: asked.actor, desktopId: asked.desktopId, detail: asked.detail, code: asked.code, failure: asked.failure }, { title: 'Host 업데이트 요청', actor: '서버', desktopId: 'pve-149', detail: ['0.2.59 → 0.2.60', '자동 업데이트'], code: undefined, failure: false });
  const stopped = auditEntry({ id: 2, created_at: Date.now(), event: 'host_auto_update_stopped', actor: 'server', subject: 'pve-149:0.2.60:install_failed' }, new Map(), desktops);
  assert.deepEqual({ title: stopped.title, actor: stopped.actor, desktopId: stopped.desktopId, detail: stopped.detail, code: stopped.code, failure: stopped.failure }, { title: 'Host 자동 업데이트 멈춤', actor: '서버', desktopId: 'pve-149', detail: ['Host 0.2.60'], code: 'install_failed', failure: true });
  assert.ok(stopped.codeLabel, 'the reason has words'); assert.equal(causeCell(stopped), stopped.codeLabel);
  for (const [event, title] of [['host_auto_update_on', 'Host 자동 업데이트 켬'], ['host_auto_update_off', 'Host 자동 업데이트 끔']]) {
    const entry = auditEntry({ id: 3, created_at: Date.now(), event, actor: 'owner', subject: '' }, new Map([['owner', { id: 'owner', username: 'owner' }]]), desktops);
    assert.deepEqual({ title: entry.title, actor: entry.actor, failure: entry.failure }, { title, actor: 'owner', failure: false });
  }
});

test('while the switch is on the page asks every 5 s and is drawn again only when the answer differs; a switch that is being set stays as asked', async t => {
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval', 'Date'], now: Date.parse('2026-12-24T07:00:00.000Z') });
  let reads = 0, answer = on({}), put = null;
  const summary = () => ({ ...inventory.hostUpdates, auto: answer });
  const inventory = fixture(on({}));
  const f = await loadAdmin(t, 'host-auto-update-poll', user, inventory, { respond: (url, options) => {
    if (url.endsWith('/host-updates/auto') && options.method === 'PUT') return new Promise(resolve => { put = () => resolve({ ok: true, status: 200, json: async () => answer }); });
    if (url.endsWith('/host-updates') && (options.method ?? 'GET') === 'GET') { reads++; return { ok: true, status: 200, json: async () => summary() }; }
    return null;
  } });
  f.navigate('updates'); await f.settle();
  const row = autoRow(f.content); assert.equal(row.querySelector('small').textContent, '켜짐 · 2대 남음. 10분 동안 쓰지 않은 VM부터 올려요.');
  // The poll, and the read it starts two seconds later: the same answer leaves the page as it is (the very same nodes).
  const poll = async () => { t.mock.timers.tick(5000); await f.settle(); t.mock.timers.tick(2000); await f.settle(); };
  await poll(); await poll();
  assert.ok(reads >= 2, 'the line is read again while the page shows it'); assert.equal(autoRow(f.content), row, 'not drawn again');
  // The server stopped: the next answer is drawn.
  answer = on({ state: 'stopped', stoppedBy: { desktopId: 'pve-149', code: 'install_failed' }, failed: [{ desktopId: 'pve-149', code: 'install_failed' }], remaining: 1, needsPerson: 1 });
  await poll();
  assert.notEqual(autoRow(f.content), row); assert.equal(autoRow(f.content).querySelector('small').textContent, '멈췄어요: TESTER에서 실패했어요. 확인한 뒤 껐다 켜면 나머지를 이어서 올려요.');
  // Turned off, and the answer to that is on its way while the page is drawn again for another reason: the switch shows what was asked and takes no press.
  f.change(autoRow(f.content).querySelector('input[data-host-auto-update]'), false); await f.settle();
  assert.equal(typeof put, 'function');
  answer = on({ state: 'stopped', stoppedBy: { desktopId: 'pve-149', code: 'install_failed' }, failed: [{ desktopId: 'pve-149', code: 'install_failed' }], remaining: 0, needsPerson: 2 });
  await poll();
  let input = autoRow(f.content).querySelector('input[data-host-auto-update]');
  assert.equal(input.checked === true || input.hasAttribute('checked'), false, 'as asked: off'); assert.equal(input.disabled === true || input.hasAttribute('disabled'), true);
  answer = off; put(); await f.settle();
  input = autoRow(f.content).querySelector('input[data-host-auto-update]');
  assert.equal(input.hasAttribute('checked'), false); assert.equal(input.disabled === true || input.hasAttribute('disabled'), false);
  assert.equal(autoRow(f.content).querySelector('small').textContent, '켜 두면 새 Host가 나올 때 쓰지 않는 VM부터 서버가 올려요. 한 대를 먼저 올려 보고 나머지를 올리며, 연결은 끊지 않아요.');
  // Off: the page no longer asks for that line.
  const before = reads; await poll(); await poll(); assert.equal(reads, before);
});
