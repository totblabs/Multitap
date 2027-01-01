// A VM that was moved to another Proxmox, before the console that looks for it, and the questions on the way: what is offered
// while nothing is known to be wrong, what is not offered while the same Windows runs elsewhere, and that no question is
// answered by the press that opened it. Before a stand-in of the server (admin-several-proxmox-harness.mjs).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { iso } from './admin-ui-harness.mjs';
import { D, answer, refused, link, place, localPc, block, pasted, open, requests } from './admin-several-proxmox-harness.mjs';

const find = 'Proxmox에서 찾기', keep = '로컬 PC로 남기기', alerts = f => [...f.detail.querySelectorAll('[data-problem]')].map(node => node.getAttribute('data-problem'));
const edit = (id, values, host) => inventory => { Object.assign(inventory.desktops.find(d => d.id === id), values); if (host) Object.assign(inventory.fixtureHosts.find(row => row.desktopId === id), host); };
const moved = (...places) => ({ candidates: [{ desktopId: 'pve-101', name: '업무 A', kind: 'vm', online: true, ready: true, places }], unread: [] });
const old = (extra = {}) => place(1, 101, { node: 'pve-fixture', current: true, ...extra });
const finds = f => [...f.detail.querySelectorAll('button')].filter(node => node.textContent === find), count = f => finds(f).length, power = f => f.buttons(f.detail).filter(text => ['켜기', '다시 시작', '끄기'].includes(text));
const close = async f => { f.dialog.close(); await f.settle(); await f.settle(); };

test('every registered VM can be looked for in the other Proxmox servers, whatever is known of its own', async t => {
  const at = async (name, connections, values = {}) => open(t, 'find-' + name, { hash: '#/desktops/pve-101', connections, found: moved(old()), edit: edit('pve-101', values) });
  // Nothing is wrong: a quiet button beside the name of its Proxmox, no warning, and the dialog says that nothing is to be done.
  const well = await at('well', [link(1, '본사'), link(2, '지점')]); assert.equal(count(well), 1); assert.deepEqual(alerts(well), []); assert.match(finds(well)[0].className, /quiet/);
  assert.match(finds(well)[0].closest('div').textContent, /^Proxmox본사/); assert.deepEqual(power(well), ['다시 시작', '끄기']); await well.press(well.detail, find); assert.match(well.dialog.textContent, /VM은 지금 자리에 있어요/); assert.match(well.dialog.textContent, /다른 Proxmox로 옮긴 VM을 찾아요/);
  // Silent for an hour, for two days, and not used.
  const hour = { state: 'error', errorCode: 'proxmox_unreachable' }, days = { ...hour, checkedAt: iso(-2 * D) };
  const short = await at('hour', [link(1, '본사', hour), link(2, '지점')], { pve_power_status: 'unknown', pve_power_error: 'proxmox_unreachable' }); assert.equal(count(short), 1); assert.deepEqual(alerts(short), []);
  const long = await at('days', [link(1, '본사', days), link(2, '지점')]); assert.equal(count(long), 1); assert.deepEqual(alerts(long), ['proxmox-gone']); assert.ok(long.buttons(long.detail).includes(keep));
  const off = await at('off', [link(1, '본사', { off: true }), link(2, '지점')]); assert.equal(count(off), 1); assert.deepEqual(alerts(off), ['proxmox-off']); assert.ok(off.buttons(off.detail).includes(keep)); assert.deepEqual(power(off), []);
  const gone = await at('gone', [link(1, '본사'), link(2, '지점')], { pve_power_error: 'proxmox_vm_not_found' }); assert.equal(count(gone), 1);
  // With one there is nowhere else to look.
  for (const [name, row] of [['well', {}], ['hour', hour], ['days', days], ['off', { off: true }]]) { const one = await at('one-' + name, [link(1, null, row)]); assert.equal(count(one), 0, name); assert.doesNotMatch(one.detail.textContent, /Proxmox본사/); }
});
test('its Host answers although the VM is off: said in the list, in the window and on 홈, and it cannot be turned on', async t => {
  const twin = edit('pve-101', { pve_power_status: 'stopped', runsElsewhere: true }), why = /Host는 연결됐는데 이 VM은 꺼져 있어요/;
  const f = await open(t, 'twin', { hash: '#/desktops/pve-101', edit: twin, found: moved(old({ status: 'stopped', copy: true }), place(2, 301)) });
  const row = [...f.content.querySelectorAll('.vm-table tbody tr')].find(node => /업무 A/.test(node.textContent)); assert.match(row.textContent, /Host는 연결됐는데 VM은 꺼져 있어요/); assert.match(row.textContent, /접속 가능/);
  assert.deepEqual(alerts(f), ['runs-elsewhere']); assert.match(f.detail.textContent, why); assert.match(f.detail.textContent, /다른 Proxmox로 옮겼으면 ‘Proxmox에서 찾기’를 누르세요/); assert.equal(count(f), 1); assert.deepEqual(power(f), []);
  // Its own VM, off, is not asked about: the one that runs is the one.
  await f.press(f.detail, find); assert.match(f.dialog.textContent, /VM 301 · win-301 \(지점 · pve\)/); assert.doesNotMatch(f.dialog.textContent, /여러 곳에|사본/); await close(f);
  await f.go('overview'); const group = f.content.querySelector('[data-todo=elsewhere]'); assert.match(group.textContent, /Host는 연결됐는데 VM은 꺼진 데스크톱 1대/); assert.match(group.textContent, /업무 A.*VM 101 \(본사 · pve-fixture\)/);
  await f.press(group, find); assert.match(f.dialog.textContent, /업무 A · Proxmox에서 찾기/);
  // With one Proxmox: no search, and no 켜기 either.
  const one = await open(t, 'twin-one', { hash: '#/desktops/pve-101', edit: twin, connections: [link(1, null)] });
  assert.match(one.detail.textContent, why); assert.match(one.detail.textContent, /같은 Windows가 다른 곳에서 켜져 있는 것 같아요\. 복원한 사본인지 확인하세요/); assert.equal(count(one), 0); assert.deepEqual(power(one), []); assert.doesNotMatch(one.detail.textContent, /Proxmox에서 찾기/);
  await one.go('overview'); const alone = one.content.querySelector('[data-todo=elsewhere]'); assert.match(alone.textContent, /복원한 사본인지/); assert.deepEqual(one.buttons(alone), []); assert.ok([...alone.querySelectorAll('a')].some(node => node.textContent === '데스크톱 열기'));
  // Its Host went away meanwhile: the only one there is, and it may be turned on.
  const back = await open(t, 'twin-over', { hash: '#/desktops/pve-101', edit: edit('pve-101', { pve_power_status: 'stopped', runsElsewhere: true }, { connected: false }) }); assert.deepEqual(alerts(back), []); assert.deepEqual(power(back), ['켜기']);
});
test('a start the server refuses because the Windows runs elsewhere says why, and the window shows it from then on', async t => {
  const f = await open(t, 'twin-refused', { hash: '#/desktops/pve-102', routes: (path, method, body, state, inventory) => {
    if (path !== '/desktops/pve-102/power') return null;
    edit('pve-102', { runsElsewhere: true }, { connected: true })(inventory); return refused(409, 'desktop_runs_elsewhere');
  } });
  assert.deepEqual(power(f), ['켜기']); await f.press(f.detail, '켜기');
  assert.match(f.notice(), /켜면 같은 Windows가 둘이 되어 켜지 않았어요/); await f.settle(); await f.go('log'); f.navigate('desktops'); await f.settle(); f.pickVm('pve-102'); await f.settle(); assert.deepEqual(alerts(f), ['runs-elsewhere']); assert.deepEqual(power(f), []);
});
test('a VM that is gone while its Host answers has no power buttons beside that sentence', async t => {
  for (const connections of [[link(1, '본사'), link(2, '지점')], [link(1, null)]]) for (const code of ['proxmox_vm_not_found', 'proxmox_machine_uuid_mismatch']) for (const status of ['unknown', 'running']) {
    const f = await open(t, ['gone-power', connections.length, code, status].join('-'), { hash: '#/desktops/pve-101', connections, edit: edit('pve-101', { pve_power_error: code, pve_power_status: status }) });
    assert.match(f.detail.textContent, /연결은 되지만 전원과 Console은 쓸 수 없어요/); assert.deepEqual(power(f), []); assert.ok(f.buttons(f.detail).includes(find)); assert.ok(![...f.detail.querySelectorAll('.desktop-host-summary dt')].some(node => node.textContent === '콘솔'));
  }
});
test('linked elsewhere: what to do with the VM it was before, until somebody has read it', async t => {
  const run = async (name, options) => {
    const f = await open(t, 'old-' + name, { hash: '#/desktops/pve-101', found: moved(place(2, 301)), routes: path => path.endsWith('/link-vm') ? answer(200, { desktopId: 'pve-101', formerId: null }) : null, ...options });
    await f.press(f.detail, find); const row = f.dialog.querySelector('[data-link]'); await f.press(row.querySelector('button') ? row : f.dialog, row.querySelector('button')?.textContent ?? 'Proxmox에 연결하기'); assert.match(f.notice(), /Proxmox에 연결했어요: 업무 A/); return f;
  };
  const f = await run('there', {}); assert.match(f.notice(), /옛 VM이 본사에 남아 있으면 켜지 말고, 그 VM의 자동 시작\(Start at boot\)도 끄세요/); assert.equal(document.querySelector('#notice').hasAttribute('data-passing'), false, 'it does not go away by itself');
  await f.press(document.querySelector('#notice'), '확인'); assert.equal(f.notice(), '');
  // It is known to be gone; two that changed places both run.
  const gone = await run('gone', { edit: edit('pve-101', { pve_power_error: 'proxmox_vm_not_found' }) }); assert.doesNotMatch(gone.notice(), /옛 VM/);
  const swap = await run('swap', { found: { candidates: [{ ...moved(place(1, 102, { takenBy: { id: 'pve-102', name: 'Linux 보관' } })).candidates[0], ready: false }], unread: [] } }); assert.doesNotMatch(swap.notice(), /옛 VM/);
});
test('looked for and only the VM that is off was found: the one that runs is somewhere not connected', async t => {
  const f = await open(t, 'apart', { hash: '#/desktops/pve-101', edit: edit('pve-101', { pve_power_status: 'stopped', runsElsewhere: true }), found: moved(old({ status: 'stopped', copy: true })) });
  await f.press(f.detail, find); assert.match(f.dialog.textContent, /켜져 있는 같은 VM을 찾지 못했어요/); assert.match(f.dialog.textContent, /연결하지 않은 Proxmox로 옮겼으면 그 Proxmox를 먼저 추가하세요/); assert.equal(f.dialog.querySelectorAll('[data-link]').length, 0);
});

// ---- a question in the place of another ----
test('a second press answers no question that only just took the place of another', async t => {
  const post = (path, method) => path === '/proxmox/connections' && method === 'POST', f = await open(t, 'twice-same', { routes: (path, method, body) => post(path, method) ? refused(409, 'proxmox_same_machines', { connection: 1, name: '본사', same: 1, of: 3, confirm: 'cd'.repeat(16) }) : null });
  const sent = () => f.calls.filter(([method, path]) => post(path, method)).length;
  await f.press(f.content, 'Proxmox 서버 추가'); f.type('name', '별관'); f.type('secretBlock', block(pasted));
  // The first one is not held up: nothing stood in its place.
  await f.submit({ atOnce: true }); assert.equal(sent(), 1); assert.match(f.dialog.textContent, /이미 연결한 Proxmox 같아요/);
  await f.submit({ atOnce: true }); assert.equal(sent(), 1); assert.equal(f.focused()?.id, 'modal-title', 'Enter does nothing there'); assert.match(f.dialog.textContent, /이미 연결한 Proxmox 같아요/); assert.equal(document.querySelector('#modal-save').disabled, false);
  f.later(600); await f.submit({ atOnce: true }); assert.equal(sent(), 1); f.later(200); await f.submit({ atOnce: true }); assert.equal(sent(), 2);
});
test('a second press neither cuts somebody off nor removes the Proxmox after its last desktop', async t => {
  const busy = await open(t, 'twice-keep', { hash: '#/desktops/pve-102', connections: [link(1, '본사', { off: true }), link(2, '지점')], routes: (path, method, body) => path !== '/desktops/pve-102/to-local-pc' ? null : body.endSessions ? answer(200, { desktopId: 'pc-9', formerId: 'pve-102' }) : refused(409, 'desktop_in_use', { account: 'lee' }) });
  await busy.press(busy.detail, keep); await busy.submit({ atOnce: true }); await busy.submit({ atOnce: true });
  assert.match(busy.dialog.textContent, /lee/); assert.equal(busy.focused()?.id, 'modal-title', 'not the tick of 먼저 알리기'); assert.deepEqual(busy.calls.filter(([, path]) => path.endsWith('/to-local-pc')).map(([, , body]) => body), [{ confirm: true }]);
  const last = await open(t, 'twice-last', { hash: '#/proxmox/2', edit: edit('pve-101', { pve_conn: 2 }), routes: (path, method, body, state, inventory) => {
    if (method === 'DELETE') return answer(200, { proxmoxConnections: state.connections });
    if (!path.endsWith('/to-local-pc')) return null; edit('pve-101', { kind: 'pc', localPcApproved: true, pve_conn: null, pve_vmid: null, pve_node: null })(inventory); return answer(200, { desktopId: 'pve-101', formerId: null });
  } });
  await last.press(last.detail, 'Proxmox 서버 지우기'); await last.press(last.dialog.querySelector('[data-left]'), keep); await last.submit(); assert.match(last.dialog.textContent, /연결만 지워요/);
  await last.submit({ atOnce: true }); assert.equal(last.calls.some(([method]) => method === 'DELETE'), false); await last.submit(); assert.equal(last.calls.filter(([method]) => method === 'DELETE').length, 1);
});

// ---- leaving a Proxmox ----
test('removing: the one that goes is not missed in the search, the desktop can stay as a local PC, and closing leads back', async t => {
  const connections = [link(1, '본사'), link(2, '지점'), link(3, '창고', { off: true })];
  const f = await open(t, 'leave', { hash: '#/proxmox/1', connections, found: { candidates: [], unread: [{ connection: 1, name: '본사', errorCode: 'proxmox_unreachable' }] } });
  const left = () => f.dialog.querySelectorAll('[data-left]').length;
  await f.press(f.detail, 'Proxmox 서버 지우기'); assert.equal(left(), 3); await f.press(f.dialog.querySelector('[data-left="pve-101"]'), '다른 Proxmox에서 찾기');
  assert.match(f.dialog.textContent, /다른 Proxmox에는 없어요/); assert.doesNotMatch(f.dialog.textContent, /본사 서버는 읽지 못했어요|답하면 다시/); assert.match(f.dialog.textContent, /쓰지 않는 Proxmox\(창고\)는 찾지 않았어요/); assert.ok(f.buttons(f.dialog).includes(keep));
  await close(f); assert.equal(f.dialog.open, true); assert.equal(left(), 3, 'the list again');
  // Also from the question behind it, and the list itself closes for good.
  await f.press(f.dialog.querySelector('[data-left="pve-101"]'), '다른 Proxmox에서 찾기'); await f.press(f.dialog, keep); assert.match(f.dialog.textContent, /이름, 배정, 권한은 그대로예요/); await close(f); assert.equal(left(), 3);
  await f.press(f.dialog.querySelector('[data-left="pve-101"]'), keep); await close(f); assert.equal(left(), 3); await f.press(f.dialog.querySelector('[data-left="pve-101"]'), '데스크톱 삭제'); await close(f); assert.equal(left(), 3);
  await close(f); assert.equal(f.dialog.open, false); assert.equal(f.calls.some(([method, path]) => method === 'DELETE' || path.endsWith('/to-local-pc')), false);
  // Another one did not answer: that is said by its name, and it can still stay.
  const g = await open(t, 'leave-unread', { hash: '#/proxmox/1', connections, found: { candidates: [], unread: [{ connection: 1, name: '본사', errorCode: 'proxmox_unreachable' }, { connection: 2, name: '지점', errorCode: 'proxmox_unreachable' }] } });
  await g.press(g.detail, 'Proxmox 서버 지우기'); await g.press(g.dialog.querySelector('[data-left="pve-101"]'), '다른 Proxmox에서 찾기'); assert.match(g.dialog.textContent, /지점 서버는 읽지 못했어요/); assert.doesNotMatch(g.dialog.textContent, /본사(, 지점)? 서버는/); assert.ok(g.buttons(g.dialog).includes(keep));
  // The one being removed is not used: that it was not searched says nothing.
  const h = await open(t, 'leave-off', { hash: '#/proxmox/1', connections: [link(1, '본사', { off: true }), link(2, '지점')] });
  await h.press(h.detail, 'Proxmox 서버 지우기'); await h.press(h.dialog.querySelector('[data-left="pve-101"]'), '다른 Proxmox에서 찾기'); assert.doesNotMatch(h.dialog.textContent, /찾지 않았어요/);
});

// ---- why a VM is asked about ----
const pc = (ready, ...places) => ({ candidates: [{ desktopId: 'pc-a', name: '회의실', kind: 'pc', online: true, ready, places }] });
const asked = async (t, name, options) => { const f = await open(t, 'why-' + name, { hash: '#/desktops/pc-a', pcs: [localPc('pc-a', '회의실')], ...options }); await f.settle(); await f.press(f.detail, 'Proxmox에 연결하기'); return { ...f, row: f.dialog.querySelector('[data-link="pc-a"]') }; };
test('asked because of a copy, or because one was read only in part: each says what is so', async t => {
  const copy = await asked(t, 'copy', { found: pc(false, place(1, 201), place(2, 201, { status: 'stopped', copy: true })) });
  assert.match(copy.row.textContent, /꺼져 있는 같은 VM이 또 있어요: VM 201 · win-201 \(지점 · pve\)/); assert.doesNotMatch(copy.dialog.textContent, /읽지는 못했어요|찾아보지는/); assert.ok(copy.buttons(copy.row).includes('연결하기'));
  const part = await asked(t, 'part', { found: pc(false, place(1, 201)) }); assert.match(part.row.textContent, /본사의 VM을 모두 읽지는 못했어요/); assert.doesNotMatch(part.dialog.textContent, /다른 Proxmox까지/);
  const one = await asked(t, 'one', { connections: [link(1, null)], found: pc(false, place(1, 201)) }); assert.match(one.row.textContent, /^회의실VM 201 · win-201 \(pve\).*Proxmox의 VM을 모두 읽지는 못했어요/); assert.doesNotMatch(one.dialog.textContent, /다른 Proxmox/);
  // Looked for now: the same, and it is not named a second time below; one that answered in part was read.
  const f = await open(t, 'why-find', { hash: '#/desktops/pve-101', found: { candidates: [{ ...moved(place(2, 301)).candidates[0], ready: false }], unread: [{ connection: 1, name: '본사', errorCode: 'proxmox_lookup_incomplete' }, { connection: 2, name: '지점', errorCode: 'proxmox_lookup_incomplete' }] } });
  await f.press(f.detail, find); assert.match(f.dialog.textContent, /지점의 VM을 모두 읽지는 못했어요/); assert.match(f.dialog.textContent, /본사 서버는 일부만 읽었어요/); assert.doesNotMatch(f.dialog.textContent, /서버는 읽지 못했어요|지점 서버/);
  // Nowhere, and only a part was read: nobody is to wait for an answer that came; one that did not answer is waited for.
  for (const [errorCode, text, not] of [['proxmox_lookup_incomplete', /읽지 못한 VM 가운데 있을 수 있어요/, /답하면/], ['proxmox_unreachable', /읽지 못한 Proxmox가 답하면/, /VM 가운데/]]) {
    const none = await open(t, 'why-none-' + errorCode, { hash: '#/desktops/pve-101', found: { candidates: [], unread: [{ connection: 2, name: '지점', errorCode }] } });
    await none.press(none.detail, find); assert.match(none.dialog.textContent, text); assert.doesNotMatch(none.dialog.textContent, not);
  }
});
test('a VM without a Console says that it has none, for either reason', async t => {
  const f = await asked(t, 'console', { found: pc(true, place(2, 201, { consoleReady: false })) }); assert.match(f.row.textContent, /이 VM은 Console을 쓸 수 없어요\. 권한이 없거나 화면 장치가 없어요\./);
});
test('a place chosen among several can be changed, also by the arrow keys, and what was said about one is not said of the next', async t => {
  let answers = [refused(409, 'vm_off_confirmation_required')];
  const f = await asked(t, 'pick', { found: pc(false, place(1, 201), place(2, 202, { status: 'stopped' }), place(2, 203, { takenBy: { id: 'pve-203', name: '상담' } })), routes: path => path.endsWith('/link-vm') ? answers.shift() ?? answer(200, { desktopId: 'pve-203', formerId: 'pc-a' }) : null });
  const row = () => f.dialog.querySelector('[data-link="pc-a"]'), pick = () => row().querySelector('select'), choose = async value => { f.change(pick(), value); await f.settle(); }, chosen = () => [...pick().querySelectorAll('option')].findIndex(node => node.hasAttribute('selected')) - 1;
  const bodies = () => f.calls.filter(([, path]) => path.endsWith('/link-vm')).map(([, , body]) => body); assert.deepEqual(f.buttons(row()), []);
  await choose('0'); assert.ok(pick(), 'it stays'); assert.equal(chosen(), 0); assert.ok(f.focused() === pick(), 'and has the focus'); assert.deepEqual(f.buttons(row()), ['연결하기']);
  await choose('1'); assert.equal(chosen(), 1); await f.press(row(), '연결하기'); assert.match(row().textContent, /꺼져 있는 VM이에요/); assert.ok(pick());
  await choose('2'); assert.match(row().textContent, /이미 ‘상담’ 데스크톱으로 등록된 VM/); await choose('1'); assert.deepEqual(f.buttons(row()), ['연결하기']); await choose(''); assert.equal(chosen(), -1); assert.deepEqual(f.buttons(row()), []); await choose('2');
  await f.press(row(), '합치기'); assert.deepEqual(bodies(), [{ connection: 2, node: 'pve', vmid: 202 }, { connection: 2, node: 'pve', vmid: 203, joinInto: 'pve-203' }]);
});

// ---- new settings for a connection ----
test('settings pasted into a connection: another address is named, and that open Consoles end', async t => {
  const paste = async (name, connections, hash, endpoint) => {
    const f = await open(t, 'over-' + name, { hash, connections }), scope = connections.length > 1 ? f.detail : f.content; if (connections.length > 1) await f.press(f.detail, '연결 설정');
    const form = scope.querySelector('.pve-raw-form'); form.querySelector('[name=endpoint]').value = endpoint; form.dispatchEvent(new f.window.Event('submit')); await f.settle(); return f;
  };
  const other = await paste('other', [link(1, '본사'), link(2, '지점', { desktopCount: 0 })], '#/proxmox/2', 'https://10.0.9.5:8006/');
  assert.match(other.dialog.textContent, /지점 · 연결 바꾸기/); assert.match(other.dialog.textContent, /주소가 달라요: https:\/\/10\.0\.2\.5:8006 → https:\/\/10\.0\.9\.5:8006/); assert.match(other.dialog.textContent, /열려 있는 Console은 끊겨요/); assert.equal(other.calls.some(([method]) => method === 'PUT'), false);
  const same = await paste('same', [link(1, '본사'), link(2, '지점', { desktopCount: 0 })], '#/proxmox/2', 'https://10.0.2.5:8006'); assert.doesNotMatch(same.dialog.textContent, /주소가 달라요/); assert.match(same.dialog.textContent, /열려 있는 Console은 끊겨요/);
  // With one: as it always was, except that another address is named there too.
  const one = await paste('one', [link(1, null)], '#/proxmox', 'https://10.0.1.5:8006'); assert.equal(one.dialog.querySelector('.modal-description').textContent, '지금 저장된 Proxmox 연결 설정을 새 값으로 바꿔요.\n바꾼 뒤 VM 상태를 다시 확인해요.');
  const wrong = await paste('wrong', [link(1, null)], '#/proxmox', 'https://10.0.9.5:8006'); assert.match(wrong.dialog.textContent, /주소가 달라요: https:\/\/10\.0\.1\.5:8006 → https:\/\/10\.0\.9\.5:8006/);
});
test('a certificate that changed: the command goes where the page has the place for it', async t => {
  for (const kind of ['changed', 'expired']) {
    const pin = { state: 'error', errorCode: 'proxmox_certificate_error', certificateFailure: { kind }, fingerprint: 'AA:'.repeat(31) + 'AA' };
    const many = await open(t, 'pin-' + kind, { hash: '#/proxmox/2', connections: [link(1, '본사'), link(2, '지점', pin)] }), told = many.detail.querySelector('.pin-changed-alert').textContent;
    assert.match(told, /나온 연결 설정을 ‘연결 설정’ 탭에 붙여넣으세요/); assert.ok([...many.detail.querySelectorAll('[role=tab]')].some(node => node.textContent === '연결 설정'));
    const one = await open(t, 'pin-one-' + kind, { connections: [link(1, null, pin)] }); assert.match(one.content.querySelector('.pin-changed-alert').textContent, /나온 연결 설정을 ‘연결 설정 변경’에 붙여넣으세요/);
  }
});
test('홈 names the Proxmox of a VM that asks to be approved, as the page of the desktops does', async t => {
  const vm = { connection: 2, connectionName: '지점', node: 'pve', vmid: 233, name: '신규 디자인', hasExistingHost: false }, row = async (name, connections, extra) => (await open(t, 'home-' + name, { hash: '#/overview', connections, monitor: { requests: requests(extra).requests } })).content.querySelector('[data-todo=requests]').textContent;
  const two = [link(1, '본사'), link(2, '지점')], candidates = [{ desktopId: 'pve-233', connection: 1, connectionName: '본사', node: 'pve', vmid: 233, name: '신규 디자인', hasExistingHost: false }];
  assert.match(await row('found', two, { vmLookup: { state: 'matched', vm, unread: [] } }), /VM 233 · 신규 디자인 \(지점 · pve\)/); assert.match(await row('known', two, { candidates, vmLookup: { state: 'known', unread: [] } }), /VM 233 · 신규 디자인 \(본사 · pve\)/);
  assert.match(await row('one', [link(1, null)], { vmLookup: { state: 'matched', vm: { ...vm, connection: 1, connectionName: null }, unread: [] } }), /· 신규 디자인 \(VM 233\)/);
});
