// The console with several Proxmox servers (docs/design-multi-proxmox.md chapters 2, 4, 5, 9 and 11): the list and the window of
// one, adding, switching off and removing one, and a desktop with its VM. The server side is a stand-in that answers as the
// contract says; the real one is proxmox-connections-admin.test.mjs and the tests of vm-link.
import test from 'node:test';
import assert from 'node:assert/strict';
import { iso } from './admin-ui-harness.mjs';
import { D, script, answer, refused, link, place, localPc, block, renewal, pasted, open, cellText, requests, approval } from './admin-several-proxmox-harness.mjs';

test('one Proxmox: every page is what it was with a server that knows one, and one button more', async t => {
  const connections = () => [link(1, null, { expiresAt: iso(20 * D), powerPrivilege: 'missing' })];
  const shape = async (name, given) => { const f = await open(t, name, { connections: given, hash: '#/overview', edit: inventory => { if (!given) Object.assign(inventory.proxmox, { expiresAt: iso(20 * D), powerPrivilege: 'missing' }); } }), pages = {};
    for (const page of ['overview', 'desktops', 'proxmox', 'server-info']) { await f.go(page); const copy = f.content.cloneNode(true); for (const node of copy.querySelectorAll('[data-focus=proxmox-add]')) node.remove();
      pages[page] = copy.innerHTML.replace(/\d+(초|분|시간) 전/g, '').replace(/datetime="[^"]*"/g, ''); }
    return { f, pages }; };
  const before = await shape('one-before', null), now = await shape('one-now', connections());
  assert.deepEqual(now.pages, before.pages);
  await now.f.go('proxmox');
  assert.ok(now.f.buttons(now.f.content).includes('Proxmox 서버 추가')); assert.equal(now.f.content.querySelector('.pve-table'), null);
  assert.equal(now.f.asked('/proxmox/connections/1/sync') > 0, true, 'the only one is asked by its number'); assert.equal(now.f.asked('/desktops/vm-candidates'), 0, 'and nothing else is asked');
});
test('a server from before, or taken back to: no list, nothing to add, and an open page goes on', async t => {
  const old = await open(t, 'old', { connections: null });
  assert.ok(old.content.querySelector('.pve-connection-card')); assert.ok(!old.buttons(old.content).includes('Proxmox 서버 추가')); assert.ok(old.asked('/proxmox/sync') > 0); assert.equal(old.requests.some(url => url.includes('/connections')), false);
  // The window of one is open while the server is taken back.
  const f = await open(t, 'taken-back', { hash: '#/proxmox/2' });
  assert.match(f.detail.textContent, /지점/);
  f.state.connections = null; Object.assign(f.inventory.proxmox, { endpoint: 'https://10.0.1.5:8006', tokenId: 'multitap-fixture@pve!broker', setupScriptSha256: script });
  document.querySelector('#refresh').dispatchEvent(new f.window.Event('click')); await f.settle(); await f.settle();
  assert.ok(f.content.querySelector('.pve-connection-card'), 'the page of the one there is'); assert.equal(f.content.querySelector('.pve-table'), null);
});
test('several: one row each, and the window of one has what its page had', async t => {
  const f = await open(t, 'list', { connections: [link(1, '본사'), link(2, '지점', { desktopCount: 0, expiresAt: iso(4.5 * D), powerPrivilege: 'missing' }), link(3, '창고', { off: true, desktopCount: 1, state: 'error', errorCode: 'proxmox_unreachable', expiresAt: iso(2 * D) })] });
  assert.equal(f.rows().length, 3);
  const [first, second, third] = f.rows().map(cellText);
  assert.deepEqual([first[1], first[3], first[4], first[6]], ['연결됨', 'https://10.0.1.5:8006', '3대', '200일 남음']);
  assert.match(second.join('|'), /지점.*5일 남음/); assert.ok(f.rows()[1].querySelector('.pve-due.is-bad'));
  // The one that is not used stands back and says so, whatever its last check found.
  assert.equal(third[1], '쓰지 않음'); assert.match(f.rows()[2].getAttribute('class'), /is-off/); assert.equal(f.rows()[2].querySelector('.pve-due'), null);
  assert.equal(f.asked('/proxmox/connections/3/sync'), 0, 'and is not asked');
  assert.equal(f.asked('/proxmox/connections/1/sync'), 1); assert.equal(f.asked('/proxmox/connections/2/sync'), 1);
  f.rows()[1].dispatchEvent(new f.window.Event('click')); await f.settle();
  assert.match(f.detail.textContent, /Proxmox 서버.*지점.*https:\/\/10\.0\.2\.5:8006/s);
  assert.deepEqual([...f.detail.querySelectorAll('[role=tab]')].map(tab => tab.textContent.replace(/\d+$/, '').trim()), ['기본 정보', '데스크톱', '연결 설정']);
  for (const text of ['Proxmox 서버 지우기', '이름 바꾸기', '쓰지 않음', '토큰 갱신', '주소 바꾸기', '새로고침']) assert.ok(f.buttons(f.detail).includes(text), text);
  assert.match(f.detail.textContent, /전원 권한\(VM\.PowerMgmt\)이 없어요/);
});
test('the conditions on top find by state and by name or address', async t => {
  const f = await open(t, 'query', { connections: [link(1, '본사'), link(2, '지점', { state: 'error', errorCode: 'proxmox_unreachable' }), link(3, '창고', { off: true })] });
  const choose = async (filter, query = '') => { f.change(f.content.querySelector('[data-focus=proxmox-state]'), filter); const box = f.content.querySelector('.query-box input'); box.value = query; box.dispatchEvent(new f.window.Event('input')); await f.press(f.content, '조회'); return f.rows().map(row => row.getAttribute('data-proxmox')); };
  assert.deepEqual(await choose('bad'), ['2']); assert.deepEqual(await choose('off'), ['3']); assert.deepEqual(await choose('all', '10.0.1.'), ['1']); assert.deepEqual(await choose('all', '없는'), []);
  assert.match(f.content.textContent, /맞는 Proxmox 서버가 없어요/);
});
test('a Proxmox that fails is named; several that fail are one line; one that is not used is not spoken of', async t => {
  const broken = { state: 'error', errorCode: 'proxmox_unreachable' };
  const one = await open(t, 'fail-one', { hash: '#/overview', connections: [link(1, '본사'), link(2, '지점', broken), link(3, '창고', { ...broken, off: true })] });
  await one.settle();
  assert.equal(one.todo(/연결 오류/).length, 1); assert.match(one.todo(/연결 오류/)[0].textContent, /지점 · Proxmox 연결 오류.*켜져 있는지, 주소가 맞는지/);
  assert.match(one.content.querySelector('.health-line').textContent, /Proxmox 연결 오류: 지점/); assert.doesNotMatch(one.content.textContent, /창고/);
  const two = await open(t, 'fail-two', { hash: '#/overview', connections: [link(1, '본사', broken), link(2, '지점', { ...broken, certificateFailure: { kind: 'changed' } }), link(3, '창고')] });
  assert.equal(two.todo(/연결 오류|인증서/).length, 1); assert.match(two.todo(/연결 오류/)[0].textContent, /Proxmox 연결 오류: 본사, 지점/);
  // A press of 새로고침 says both in one line as well.
  await two.go('proxmox'); await two.press(two.content, '새로고침'); assert.match(two.notice(), /^Proxmox 연결 오류: 본사, 지점/);
  const off = await open(t, 'all-off', { hash: '#/overview', connections: [link(1, '본사', { ...broken, off: true })] });
  assert.equal(off.todo(/Proxmox/).length, 0); assert.match(off.content.querySelector('.health-line').textContent, /Proxmox 쓰지 않음/);
  await off.go('proxmox'); assert.ok(off.buttons(off.content).includes('다시 쓰기')); assert.match(off.content.textContent, /쓰지 않는 Proxmox예요/); assert.equal(off.content.querySelector('.shell-setup'), null, 'not the first setup');
});
test('one that fails keeps the lists of the others usable', async t => {
  let release, held = null;
  const f = await open(t, 'slow', { connections: [link(1, '본사'), link(2, '지점', { state: 'error', errorCode: 'proxmox_unreachable' })], routes: path => path === '/proxmox/connections/2/sync' && held ? held.then(() => refused(502, 'proxmox_unreachable')) : null });
  held = new Promise(resolve => { release = resolve; }); await f.press(f.content, '새로고침');
  assert.deepEqual(f.rows().map(row => cellText(row)[1]), ['연결됨', '확인 중']); assert.equal(f.asked('/proxmox/connections/1/sync'), 2);
  await f.go('desktops'); assert.equal(f.content.querySelectorAll('.vm-list-item').length, 3, 'its list is there'); release(); await f.settle();
});
test('certificates and tokens in the banner: by name, and more than one in one line', async t => {
  const one = await open(t, 'due-one', { connections: [link(1, '본사'), link(2, '지점', { expiresAt: iso(4.5 * D) }), link(3, '창고', { off: true, expiresAt: iso(D) })] });
  assert.match(one.banner(), /지점 · Proxmox 토큰 만료 5일 전/); assert.doesNotMatch(one.banner(), /창고/);
  document.querySelector('#expiry-banner a, #expiry-banner button')?.dispatchEvent(new one.window.Event('click')); await one.settle(); assert.match(one.detail.textContent, /지점/);
  const two = await open(t, 'due-two', { connections: [link(1, '본사', { expiresAt: iso(20 * D), certificateFailure: { kind: 'expired' } }), link(2, '지점', { expiresAt: iso(4.5 * D), certificateFailure: { kind: 'changed' } })] });
  assert.match(two.banner(), /Proxmox 인증서 확인 필요: 본사, 지점/); assert.match(two.banner(), /Proxmox 토큰 갱신 필요: 본사, 지점/); assert.doesNotMatch(two.banner(), /일 전/);
});

test('adding the second: nothing is asked about the one that is there, and then its own window', async t => {
  const f = await open(t, 'add', { connections: [link(1, null)], routes: (path, method, body, state) => {
    if (path !== '/proxmox/connections' || method !== 'POST') return null;
    state.connections = [link(1, 'pve-main'), link(2, body.name ?? 'pve-annex', { endpoint: body.endpoint, desktopCount: 0 })];
    return answer(201, { connection: 2, checked: true, errorCode: null, proxmoxConnections: state.connections });
  } });
  await f.press(f.content, 'Proxmox 서버 추가');
  assert.match(f.dialog.textContent, /setup\/proxmox\.py/); assert.match(f.dialog.textContent, /클러스터는 노드 하나만/);
  // The order somebody does it in: the command, what it printed, a name if one is wanted.
  assert.deepEqual([...f.dialog.querySelectorAll('[name]')].map(field => field.getAttribute('name')).slice(0, 2), ['secretBlock', 'name']); assert.equal(f.dialog.querySelector('[name=firstName]'), null);
  assert.equal(f.dialog.querySelector('[name=name]').hasAttribute('required'), false); assert.match(f.dialog.textContent, /비워 두면 노드 이름이나 주소로/); assert.doesNotMatch(f.dialog.textContent, /지금 연결된/);
  await f.submit(); assert.match(f.error(), /연결 설정을 붙여넣으세요/); assert.equal(f.calls.some(([, path]) => path === '/proxmox/connections'), false);
  f.type('secretBlock', block(pasted)); await f.submit();
  const sent = f.calls.find(([, path]) => path === '/proxmox/connections')[2];
  assert.deepEqual({ ...sent }, pasted);
  assert.equal(f.dialog.open, false); assert.match(f.detail.textContent, /pve-annex/); assert.ok(f.asked('/proxmox/connections/2/sync') > 0, 'and its VMs are read'); assert.equal(f.rows().length, 2);
});
test('adding: probably the same Proxmox is asked about, and added when that is wanted', async t => {
  const confirm = 'cd'.repeat(16);
  const f = await open(t, 'same', { routes: (path, method, body, state) => path !== '/proxmox/connections' || method !== 'POST' ? null : body.confirmSame !== confirm ? refused(409, 'proxmox_same_machines', { connection: 1, name: '본사', same: 12, of: 30, confirm })
    : (state.connections = [...state.connections, link(3, body.name)], answer(201, { connection: 3, checked: false, errorCode: 'proxmox_audit_missing', proxmoxConnections: state.connections })) });
  await f.press(f.content, 'Proxmox 서버 추가'); assert.equal(f.dialog.querySelector('[name=firstName]'), null, 'both have names already');
  f.type('name', '별관'); f.type('secretBlock', block(pasted)); await f.submit();
  assert.match(f.dialog.textContent, /이미 연결한 Proxmox 같아요: 본사/); assert.match(f.dialog.textContent, /VM 30개 가운데 12개/); assert.match(f.dialog.textContent, /하나만 연결하면 돼요/);
  await f.press(f.dialog, '그래도 추가'); if (f.dialog.open) await f.submit();
  const posts = f.calls.filter(([, path]) => path === '/proxmox/connections'); assert.equal(posts.length, 2); assert.equal(posts[1][2].confirmSame, confirm); assert.equal(posts[1][2].secret, pasted.secret);
  // Saved, and why it could not be checked: no right to see VMs.
  assert.match(f.notice(), /저장했지만 확인하지 못했어요: 별관/); assert.match(f.notice(), /VM\.Audit/); assert.match(f.detail.textContent, /별관/); assert.equal(f.asked('/proxmox/connections/3/sync'), 0);
});
test('adding an address that is there: the fresh token can take the place of the old one', async t => {
  const f = await open(t, 'already', { routes: (path, method, body, state) => {
    if (path === '/proxmox/connections' && method === 'POST') return refused(409, 'proxmox_already_connected', { connection: 2, name: '지점' });
    if (path === '/proxmox/connections/2' && method === 'PUT') { state.connections = state.connections.map(row => row.connection === 2 ? { ...row, tokenId: body.tokenId, revision: 'f'.repeat(32) } : row); return answer(200, { proxmoxConnections: state.connections }); }
    return null;
  } });
  await f.press(f.content, 'Proxmox 서버 추가'); f.type('name', '또'); f.type('secretBlock', block(pasted)); await f.submit();
  assert.match(f.dialog.textContent, /이미 연결한 Proxmox예요: 지점/); await f.press(f.dialog, '토큰 바꾸기'); if (f.dialog.open) await f.submit();
  const put = f.calls.find(([method]) => method === 'PUT'); assert.equal(put[1], '/proxmox/connections/2'); assert.equal(put[2].tokenId, pasted.tokenId); assert.equal(put[2].revision, '2'.repeat(32), 'over the one the page showed');
  assert.match(f.notice(), /토큰을 바꿨어요: 지점/); assert.match(f.notice(), /Proxmox에서 지워도 돼요: multitap-fixture@pve/);
});
test('a name, 쓰지 않음 and 다시 쓰기: each names its own Proxmox', async t => {
  const f = await open(t, 'change', { hash: '#/proxmox/1', routes: (path, method, body, state) => method === 'PUT' && path === '/proxmox/connections/1' ? (state.connections = state.connections.map(row => row.connection === 1 ? { ...row, ...body } : row), answer(200, { proxmoxConnections: state.connections })) : null });
  await f.press(f.detail, '이름 바꾸기'); f.type('name', '  서울 본사 '); await f.submit();
  assert.deepEqual(f.calls.filter(([method]) => method === 'PUT').at(-1), ['PUT', '/proxmox/connections/1', { name: '서울 본사' }]); assert.match(f.detail.textContent, /서울 본사/);
  await f.press(f.detail, '쓰지 않음'); assert.match(f.dialog.textContent, /데스크톱 3대는 연결할 수 있지만 전원과 Console은 쓸 수 없어요/); await f.submit();
  assert.deepEqual(f.calls.filter(([method]) => method === 'PUT').at(-1)[2], { off: true });
  assert.match(f.detail.textContent, /쓰지 않는 Proxmox예요/); assert.ok(!f.buttons(f.detail).includes('토큰 갱신'));
  const asked = f.asked('/proxmox/connections/1/sync');
  await f.press(f.detail, '다시 쓰기'); assert.deepEqual(f.calls.filter(([method]) => method === 'PUT').at(-1)[2], { off: false }); assert.equal(f.asked('/proxmox/connections/1/sync'), asked + 1);
});
test('a Console or power action under way keeps it from being switched off, and that is said', async t => {
  const f = await open(t, 'busy', { hash: '#/proxmox/1', routes: (path, method) => method === 'PUT' ? refused(409, 'proxmox_connection_busy') : null });
  await f.press(f.detail, '쓰지 않음'); await f.submit(); assert.match(f.error(), /전원 작업이나 Console이 진행 중/); assert.equal(f.dialog.open, true);
});
test('removing: the desktops left have three ways out each, then it goes with its revision', async t => {
  const f = await open(t, 'remove', { hash: '#/proxmox/1', routes: (path, method, body, state, inventory) => {
    const keep = /^\/desktops\/([^/]+)\/to-local-pc$/.exec(path);
    if (keep) { const d = inventory.desktops.find(row => row.id === keep[1]); Object.assign(d, { id: 'pc-' + keep[1], former_id: keep[1], kind: 'pc', localPcApproved: true, pve_conn: null, pve_vmid: null, pve_node: null }); inventory.fixtureHosts.find(row => row.desktopId === keep[1]).desktopId = d.id; return answer(200, { desktopId: d.id, formerId: keep[1] }); }
    if (method === 'DELETE') { state.connections = state.connections.filter(row => row.connection !== 1); return answer(200, { proxmoxConnections: state.connections }); }
    return null;
  } });
  await f.press(f.detail, 'Proxmox 서버 지우기');
  const left = () => [...f.dialog.querySelectorAll('[data-left]')];
  assert.equal(left().length, 3); assert.match(f.dialog.textContent, /등록된 데스크톱이 3대 남아 있어요/); assert.deepEqual(f.buttons(left()[0]), ['다른 Proxmox에서 찾기', '로컬 PC로 남기기', '데스크톱 삭제']);
  for (let count = 3; count > 0; count--) { assert.equal(left().length, count); await f.press(left()[0], '로컬 PC로 남기기'); assert.match(f.dialog.textContent, /이름, 배정, 권한은 그대로예요/); await f.submit(); await f.settle(); }
  assert.deepEqual(f.calls.filter(([, path]) => path.endsWith('/to-local-pc')).map(([, , body]) => body), [{ confirm: true }, { confirm: true }, { confirm: true }]);
  assert.match(f.dialog.textContent, /연결만 지워요\. Proxmox와 VM은 그대로예요/); assert.equal(f.calls.some(([method]) => method === 'DELETE'), false);
  await f.submit();
  assert.deepEqual(f.calls.find(([method]) => method === 'DELETE'), ['DELETE', '/proxmox/connections/1', { revision: '1'.repeat(32) }]);
  assert.match(f.notice(), /지웠어요: 본사/); assert.match(f.notice(), /연동 계정은 Proxmox에 남아요.*multitap-fixture@pve/);
  assert.ok(f.content.querySelector('.pve-connection-card'), 'one is left: its own page again');
});

const ready = (desktopId, ...places) => ({ desktopId, name: desktopId, kind: 'pc', online: true, places, ready: true }), unsure = (desktopId, online, ...places) => ({ ...ready(desktopId, ...places), online, ready: false });
const pcs = () => [localPc('pc-a', '회의실'), localPc('pc-b', '안내'), localPc('pc-c', '상담', false), localPc('pc-d', '자료', false), localPc('pc-e', '실습'), localPc('pc-f', '진짜 PC')];
const candidates = () => [ready('pc-a', place(1, 201)), ready('pc-b', place(2, 202)), unsure('pc-c', false, place(2, 203, { status: 'stopped' })), unsure('pc-d', false, place(1, 204), place(2, 204, { status: 'stopped' })),
  unsure('pc-e', true, place(1, 205, { takenBy: { id: 'pve-205', name: '실습 VM' } })), unsure('pc-f', true, place(1, 206, { status: 'stopped', copy: true }))];
const linked = (inventory, id) => { const d = inventory.desktops.find(row => row.id === id); Object.assign(d, { id: 'pve-' + id, former_id: id, kind: 'vm', localPcApproved: undefined, pve_conn: 1, pve_vmid: 200, pve_node: 'pve', pve_power_status: 'running' }); inventory.fixtureHosts.find(row => row.desktopId === id).desktopId = d.id; return answer(200, { desktopId: d.id, formerId: id }); };
test('local PCs that are VMs: offered on 홈, on the page and in the window; the sure ones go together and one that fails stops no other', async t => {
  const f = await open(t, 'link', { hash: '#/overview', pcs: pcs(), found: { candidates: candidates() }, routes: (path, method, body, state, inventory) => {
    const id = /^\/desktops\/([^/]+)\/link-vm$/.exec(path)?.[1]; if (!id) return null;
    if (id === 'pc-a' && !body.endSessions) return refused(409, 'desktop_in_use', { account: 'kim' });
    return linked(inventory, id);
  } });
  await f.settle();
  const item = f.todo(/로컬 PC/)[0]; assert.match(item.textContent, /로컬 PC 가운데 5대는 본사, 지점의 VM이에요/, 'not the PC whose VM is a copy'); assert.match(item.textContent, /이름과 배정은 그대로예요/);
  await f.press(item, 'Proxmox에 연결하기');
  const row = id => f.dialog.querySelector(`[data-link="${id}"]`), links = () => f.calls.filter(([, path]) => path.endsWith('/link-vm'));
  assert.equal(row('pc-f'), null); assert.match(row('pc-a').textContent, /VM 201 · win-201 \(본사 · pve\)/);
  assert.match(row('pc-c').textContent, /이 VM을 켜면 ‘상담’ 데스크톱이 돼요/); assert.match(row('pc-d').textContent, /여러 곳에 있어요/); assert.match(row('pc-e').textContent, /이미 ‘실습 VM’ 데스크톱으로 등록된 VM/);
  await f.press(f.dialog, '2대 연결하기');
  assert.deepEqual(links().map(([, path, body]) => [path, body]), [['/desktops/pc-b/link-vm', { connection: 2, node: 'pve', vmid: 202 }], ['/desktops/pc-a/link-vm', { connection: 1, node: 'pve', vmid: 201 }]]);
  assert.equal(row('pc-b').getAttribute('data-phase'), 'done'); assert.equal(f.dialog.open, true);
  // The one in use says by whom, offers to tell them first, and is cut only by its own button.
  assert.match(row('pc-a').textContent, /kim 계정이 쓰고 있어요/); assert.match(row('pc-a').textContent, /먼저 알리기/);
  await f.press(row('pc-a'), '끊고 바꾸기'); assert.deepEqual(links().at(-1)[2], { connection: 1, node: 'pve', vmid: 201, endSessions: true }); assert.equal(row('pc-a').getAttribute('data-phase'), 'done');
  await f.press(row('pc-c'), '연결하기'); assert.deepEqual(links().at(-1)[2], { connection: 2, node: 'pve', vmid: 203, confirmOff: true });
  await f.press(row('pc-e'), '합치기'); assert.equal(links().at(-1)[2].joinInto, 'pve-205');
  // Two places: nothing is chosen beforehand, and nothing can be pressed before one is.
  assert.deepEqual(f.buttons(row('pc-d')), []); const pick = row('pc-d').querySelector('select'); assert.match(pick.textContent, /win-204 \(지점 · pve\) · 꺼짐/); f.change(pick, '0'); await f.settle();
  await f.press(row('pc-d'), '연결하기'); assert.deepEqual(links().at(-1)[2], { connection: 1, node: 'pve', vmid: 204 });
  f.dialog.close(); await f.settle(); await f.settle(); assert.equal(f.todo(/로컬 PC/).length, 0, 'nothing is left to offer');
});
test('with one Proxmox the check itself finds them, without a name', async t => {
  const f = await open(t, 'link-one', { connections: [link(1, null)], pcs: [localPc('pc-a', '회의실')], found: { candidates: [ready('pc-a', place(1, 201))] }, routes: (path, method, body, state, inventory) => path === '/desktops/pc-a/link-vm' ? linked(inventory, 'pc-a') : null });
  assert.match(f.content.querySelector('.pve-offer').textContent, /로컬 PC 가운데 1대는 Proxmox의 VM이에요/); await f.press(f.content.querySelector('.pve-offer'), 'Proxmox에 연결하기');
  assert.match(f.dialog.textContent, /VM 201 · win-201 \(pve\)/); await f.press(f.dialog, 'Proxmox에 연결하기');
  assert.equal(f.dialog.open, false); assert.match(f.notice(), /Proxmox에 연결했어요: 회의실/); assert.equal(f.content.querySelector('.pve-offer'), null); assert.equal(f.asked('/desktops/vm-candidates'), 0);
});
test('the window of a desktop: its Proxmox, 찾기 for a VM that is gone, 로컬 PC로 남기기 where its Proxmox is', async t => {
  const f = await open(t, 'window', { hash: '#/desktops/pve-101', connections: [link(1, '본사'), link(2, '지점'), link(3, '창고', { off: true })], found: { candidates: [{ desktopId: 'pve-101', name: '업무 A', kind: 'vm', online: true, ready: true, places: [place(2, 301)] }], unread: [{ connection: 1, name: '본사', errorCode: 'proxmox_timeout' }] },
    edit: inventory => { inventory.desktops.find(d => d.id === 'pve-101').pve_power_error = 'proxmox_vm_not_found'; Object.assign(inventory.desktops.find(d => d.id === 'pve-102'), { pve_conn: 3 }); },
    routes: (path, method, body, state, inventory) => path === '/desktops/pve-101/link-vm' ? (Object.assign(inventory.desktops.find(d => d.id === 'pve-101'), { pve_conn: 2, pve_vmid: 301, pve_power_error: null }), answer(200, { desktopId: 'pve-101', formerId: null })) : null });
  assert.match(f.detail.textContent, /Proxmox본사/); await f.press(f.detail, 'Proxmox에서 찾기');
  assert.ok(f.asked('/desktops/vm-candidates?id=pve-101') === 1); assert.match(f.dialog.textContent, /VM 301 · win-301 \(지점 · pve\)/); assert.match(f.dialog.textContent, /본사 서버는 읽지 못했어요/);
  await f.press(f.dialog, 'Proxmox에 연결하기'); assert.match(f.detail.textContent, /Proxmox지점/); assert.equal(f.detail.querySelectorAll('[data-problem]').length, 0);
  f.navigate('desktops'); await f.settle(); f.pickVm('pve-102'); await f.settle();
  assert.match(f.detail.textContent, /창고 · 쓰지 않는 Proxmox예요/); assert.deepEqual(f.buttons(f.detail.querySelector('[data-problem=proxmox-off]')), ['Proxmox에서 찾기', '로컬 PC로 남기기']);
});
test('로컬 PC로 남기기 while somebody is on it: says who, and ends the connection only then', async t => {
  let first = true;
  const f = await open(t, 'keep', { hash: '#/desktops/pve-102', connections: [link(1, '본사', { off: true }), link(2, '지점')], routes: path => path !== '/desktops/pve-102/to-local-pc' ? null : first ? (first = false, refused(409, 'desktop_in_use', { account: 'lee' })) : answer(200, { desktopId: 'pc-9', formerId: 'pve-102' }) });
  await f.press(f.detail, '로컬 PC로 남기기'); await f.submit(); assert.match(f.dialog.textContent, /lee/); assert.match(f.dialog.textContent, /먼저 알리기/); await f.submit();
  assert.deepEqual(f.calls.filter(([, path]) => path.endsWith('/to-local-pc')).map(([, , body]) => body), [{ confirm: true }, { confirm: true, endSessions: true }]);
});

test('the desktop list: a column and a condition for the Proxmox, and groups by both names', async t => {
  const f = await open(t, 'desktops', { hash: '#/desktops', edit: inventory => { inventory.desktops.find(d => d.id === 'pve-102').pve_conn = 2; } });
  const list = () => [...f.content.querySelectorAll('.vm-table tr[data-vm-id], .vm-table tbody tr')].filter(row => row.querySelector('.vm-list-item')).map(row => [row.querySelector('.vm-list-item strong').textContent, row.querySelector('.col-proxmox').textContent]);
  assert.deepEqual(new Map(list()).get('Linux 보관'), '지점'); assert.deepEqual(new Map(list()).get('업무 A'), '본사');
  f.change(f.content.querySelector('[data-focus=desktops-proxmox]'), '2'); await f.press(f.content, '조회'); assert.deepEqual(list().map(([name]) => name), ['Linux 보관']);
  await f.press(f.content, '초기화'); f.change(f.content.querySelector('.list-head input[type=checkbox]'), true); await f.settle();
  assert.match([...f.content.querySelectorAll('.vm-list-group-label')].map(node => node.textContent).join('|'), /본사 · pve-fixture.*지점 · pve-fixture/);
});
test('approving a new Host: the Proxmox by name and by number; with one nothing of it', async t => {
  const vm = { connection: 2, connectionName: '지점', node: 'pve', vmid: 233, name: '신규', hasExistingHost: false };
  const f = await approval(t, 'found', { state: 'matched', vm, unread: [] }, '확인하고 승인');
  assert.match(f.form(), /VM 233 · 신규 \(지점 · pve\)/); await f.submit();
  assert.deepEqual([f.approved()[0].connection, f.approved()[0].node, f.approved()[0].vmid], [2, 'pve', 233]);
  const one = await approval(t, 'found-one', { state: 'matched', vm: { ...vm, connection: 1, connectionName: null }, unread: [] }, '확인하고 승인', { connections: [link(1, null)] });
  assert.match(one.form(), /VM 233 · 신규 \(pve\)/); await one.submit(); assert.equal('connection' in one.approved()[0], false);
});
test('approving: the same VM in two places has to be chosen; a number typed by hand needs its Proxmox', async t => {
  const f = await approval(t, 'pick', { state: 'ambiguous', places: [place(1, 160), place(2, 161)], unread: [{ connection: 3, name: '창고', errorCode: 'proxmox_timeout' }] }, '확인하고 승인');
  assert.match(f.content.textContent, /같은 VM이 여러 곳에 있어요/); assert.match(f.content.textContent, /창고 서버는 읽지 못했어요/);
  const pick = f.dialog.querySelector('[name=place]'); assert.equal(pick.value || '', ''); await f.submit(); assert.match(f.error(), /연결할 VM을 고르세요/); assert.equal(f.approved().length, 0);
  f.type('place', '1'); await f.submit(); assert.deepEqual([f.approved()[0].connection, f.approved()[0].vmid], [2, 161]);
  const g = await approval(t, 'manual', { state: 'not_found', unread: [{ connection: 2, name: '지점', errorCode: 'proxmox_timeout' }] }, '직접 입력');
  assert.match(g.content.textContent, /읽은 Proxmox 서버에는 이 VM이 없어요/); assert.match(g.content.textContent, /지점 서버는 읽지 못했어요/);
  const chosen = g.dialog.querySelector('[name=connection]'); assert.equal(chosen.value || '', '', 'nothing beforehand'); g.type('node', 'pve'); g.type('vmid', '301'); await g.submit(); assert.match(g.error(), /어느 Proxmox 서버인지/);
  g.type('connection', '2'); await g.submit(); assert.deepEqual([g.approved()[0].connection, g.approved()[0].node, g.approved()[0].vmid], [2, 'pve', 301]);
});
test('approving: a desktop whose UUID changed is named by the administrator, never by itself', async t => {
  const vm = { connection: 1, connectionName: '본사', node: 'pve-fixture', vmid: 102, name: '보관', hasExistingHost: true, replacesName: 'Linux 보관' }, off = [localPc('pc-off', '가나다', false)];
  const f = await approval(t, 'previous', { state: 'matched', vm, unread: [] }, '확인하고 승인', { pcs: [localPc('pc-on', '켜진 PC'), ...off] });
  const pick = () => f.dialog.querySelector('[name=previousDesktopId]');
  assert.deepEqual([...pick().querySelectorAll('option')].map(node => node.textContent), ['해당 없음', 'Linux 보관 · VM 102 (본사 · pve-fixture)', '가나다 · 로컬 PC'], 'the one at that number first; none whose Host answers');
  assert.match(f.form(), /전에 쓰던 데스크톱.*이름, 배정, 권한이 이어지고/s);
  f.type('replaceExisting', 'yes'); await f.submit(); assert.equal('previousDesktopId' in f.approved()[0], false, 'nobody chose one');
  const g = await approval(t, 'previous-chosen', { state: 'matched', vm, unread: [] }, '확인하고 승인', { pcs: off }); g.type('previousDesktopId', 'pve-102'); await g.submit();
  assert.deepEqual([g.approved()[0].previousDesktopId, g.approved()[0].connection, g.approved()[0].vmid, g.approved()[0].serverMatch], ['pve-102', 1, 102, true]);
  // The server already knows which desktop it is: that question is asked instead.
  const same = await open(t, 'previous-same', { hash: '#/desktops', pcs: off, monitor: { requests: requests({ vmLookup: { state: 'matched', vm, unread: [] }, sameMachine: { desktopId: 'pc-off', kind: 'pc', name: '가나다' } }).requests } });
  await same.press(same.content.querySelector('.requests-panel') ?? same.content, '확인하고 승인'); assert.equal(same.dialog.querySelector('[name=previousDesktopId]'), null); assert.ok(same.dialog.querySelector('[name=sameDesktopId]'));
  // The same as a local PC: it keeps the name of the desktop it was, until another one is typed.
  const pc = await approval(t, 'previous-pc', { state: 'not_found', unread: [] }, '로컬 PC로 등록', { pcs: off, routes: path => /approve-pc$/.test(path) ? answer(200, { ok: true }) : null });
  const name = () => pc.dialog.querySelector('[name=name]').value; assert.equal(name(), 'DESKTOP-NEW');
  pc.type('previousDesktopId', 'pc-off'); assert.equal(name(), '가나다'); pc.type('previousDesktopId', 'none'); assert.equal(name(), 'DESKTOP-NEW'); pc.type('name', '내 이름'); pc.type('previousDesktopId', 'pc-off'); assert.equal(name(), '내 이름');
  pc.type('acknowledgeCode', 'yes'); pc.type('acknowledgeUnlinked', 'yes'); await pc.submit();
  const sent = pc.calls.find(([, path]) => /approve-pc$/.test(path))[2]; assert.deepEqual([sent.name, sent.previousDesktopId, sent.desktopId], ['내 이름', 'pc-off', undefined]);
});
test('a Proxmox that is not used is never asked: wherever no VM was found, that is said by name', async t => {
  const connections = [link(1, '본사'), link(2, '지점'), link(3, '창고', { off: true })], lines = f => [...f.content.querySelectorAll('[data-unread]')].map(node => node.textContent).join('|');
  const f = await approval(t, 'off-manual', { state: 'not_found', unread: [{ connection: 2, name: '지점', errorCode: 'proxmox_timeout' }] }, '직접 입력', { connections });
  assert.match(lines(f), /지점 서버는 읽지 못했어요\.\n쓰지 않는 Proxmox\(창고\)는 찾지 않았어요\./); assert.match(f.form(), /쓰지 않는 Proxmox\(창고\)는 찾지 않았어요/);
  const found = await open(t, 'off-found', { hash: '#/desktops', connections, monitor: { requests: requests({ vmLookup: { state: 'matched', vm: { connection: 2, connectionName: '지점', node: 'pve', vmid: 233, name: '신규', hasExistingHost: false }, unread: [] } }).requests } }); assert.equal(lines(found), '', 'not where it was found');
  // All of them are off: nothing is connected anew, they are only not used.
  const none = await open(t, 'off-all', { hash: '#/desktops', connections: [link(1, '본사', { off: true })], monitor: { requests: requests({ vmLookup: { state: 'unavailable', errorCode: 'proxmox_not_configured', unread: [] } }).requests } });
  assert.match(none.content.textContent, /쓰지 않는 Proxmox\(본사\)는 찾지 않았어요/); assert.doesNotMatch(none.content.textContent, /아직 Proxmox에 연결하지 않았어요/); assert.ok(!none.buttons(none.content).includes('직접 입력'), 'no Proxmox to type a number for');
  const window = await open(t, 'off-window', { hash: '#/desktops/pve-101', connections, edit: inventory => { inventory.desktops.find(d => d.id === 'pve-101').pve_power_error = 'proxmox_vm_not_found'; } });
  await window.press(window.detail, 'Proxmox에서 찾기'); assert.match(window.dialog.textContent, /같은 VM을 찾지 못했어요/); assert.match(window.dialog.textContent, /쓰지 않는 Proxmox\(창고\)는 찾지 않았어요/);
});
test('two VMs that changed their numbers: both change places with one button; refused, that is said', async t => {
  const at = { connection: 1, connectionName: '본사', node: 'pve-fixture' }, moved = extra => ({ candidates: [{ desktopId: 'pve-101', name: '업무 A', kind: 'vm', online: true, ready: false, places: [place(1, 102, { ...at, takenBy: { id: 'pve-102', name: 'Linux 보관' } }), ...extra] }], unread: [] });
  const lost = inventory => { inventory.desktops.find(d => d.id === 'pve-101').pve_power_error = 'proxmox_machine_uuid_mismatch'; };
  const swap = async (name, answerOf, extra = []) => { const f = await open(t, 'swap-' + name, { hash: '#/desktops/pve-101', found: moved(extra), edit: lost, routes: (path, method, body) => path === '/desktops/pve-101/link-vm' ? answerOf(body) : null }); await f.press(f.detail, 'Proxmox에서 찾기'); return { ...f, sent: () => f.calls.filter(([, path]) => path.endsWith('/link-vm')).map(([, , body]) => body) }; };
  const f = await swap('done', () => answer(200, { desktopId: 'pve-101', formerId: null }));
  assert.match(f.dialog.textContent, /지금 ‘Linux 보관’ 데스크톱이 써요\.\n두 VM의 번호가 서로 바뀌었으면 ‘업무 A’ 데스크톱과 자리를 함께 바꿔요/); await f.press(f.dialog, '서로 바꾸기');
  assert.deepEqual(f.sent(), [{ connection: 1, node: 'pve-fixture', vmid: 102 }]); assert.equal(f.dialog.open, false);
  const taken = same => refused(409, 'vm_already_registered', { id: 'pve-102', name: 'Linux 보관', same });
  const g = await swap('refused', () => taken(false)); await g.press(g.dialog, '서로 바꾸기');
  assert.match(g.dialog.textContent, /바꾸지 않았어요\. ‘Linux 보관’의 VM이 101번에 켜져 있지 않아요/); assert.ok(!g.buttons(g.dialog).includes('서로 바꾸기')); assert.equal(g.dialog.open, true);
  // The same machine is registered there: then it is one desktop, not two.
  const h = await swap('same', body => body.joinInto ? answer(200, { desktopId: 'pve-102', formerId: 'pve-101' }) : taken(true)); await h.press(h.dialog, '서로 바꾸기'); await h.press(h.dialog, '합치기'); assert.equal(h.sent().at(-1).joinInto, 'pve-102');
  // It stands where it stood (`current`): said, and nothing to press.
  const here = await open(t, 'swap-here', { hash: '#/desktops/pve-101', edit: lost, found: { candidates: [{ desktopId: 'pve-101', name: '업무 A', kind: 'vm', online: true, ready: false, places: [place(1, 101, { ...at, current: true })] }], unread: [] } });
  await here.press(here.detail, 'Proxmox에서 찾기'); assert.match(here.dialog.textContent, /VM은 지금 자리에 있어요/); assert.doesNotMatch(here.dialog.textContent, /연결하기|로컬 PC로 남기기/);
});
test('deleting a desktop whose VM is not found says where to look first', async t => {
  const f = await open(t, 'delete', { hash: '#/desktops/pve-102', edit: inventory => { inventory.desktops.find(d => d.id === 'pve-102').pve_power_error = 'proxmox_vm_not_found'; } });
  await f.press(f.detail, '삭제'); assert.match(f.dialog.textContent, /VM을 다른 Proxmox로 옮겼다면 지우지 말고 ‘Proxmox에서 찾기’를 누르세요/);
  const g = await open(t, 'delete-there', { hash: '#/desktops/pve-102' }); await g.press(g.detail, '삭제'); assert.doesNotMatch(g.dialog.textContent, /Proxmox에서 찾기/);
});
test('자원 names a node with its Proxmox, and a Proxmox that stopped answering is seen without a press', async t => {
  let gone = false;
  const f = await open(t, 'resources', { hash: '#/overview', routes: (path, method, body, state) => {
    if (path !== '/resources') return null; const row = connection => ({ node: 'pve', connection, running: 2, vcpusUsed: 1, vcpusAssigned: 4, memoryUsedBytes: 1, memoryTotalBytes: 2 });
    return answer(200, { protocol: 'admin-resources-v1', server: { cpuPercent: null, memoryUsedBytes: null, memoryTotalBytes: null, uptimeSeconds: 1 }, desktops: [], nodes: [row(1), row(2)], proxmox: { configured: true, reachable: true },
      proxmoxConditions: state.connections.map(({ connection, off, revision }) => ({ connection, off, revision, ...(gone && connection === 2 ? { state: 'error', errorCode: 'proxmox_unreachable' } : { state: 'ok', errorCode: null }) })) });
  } });
  assert.deepEqual([...f.content.querySelectorAll('.res-nodes td.col-node')].map(cell => cell.textContent), ['본사 · pve', '지점 · pve']);
  gone = true; document.querySelector('#refresh').dispatchEvent(new f.window.Event('click')); await f.settle(); await f.settle(); await f.press(f.content, '새로고침');
  assert.match(f.content.querySelector('.health-line').textContent, /Proxmox 연결 오류: 지점/);
});

test('the records: new events in words, and the keys with a number name their Proxmox', async () => {
  const { auditEntry, collect, routineAudit } = await import('../admin/js/timeline.js'), entry = (event, subject) => auditEntry({ id: 1, created_at: Date.now(), event, subject, actor: 'server' }, new Map(), new Map([['pve-7', { id: 'pve-7', name: '업무' }]]), n => ({ 1: '본사', 2: '지점' })[n] ?? 'Proxmox ' + n);
  for (const [event, title] of Object.entries({ added: 'Proxmox 서버 추가', changed: 'Proxmox 연결 설정 변경', renamed: 'Proxmox 이름 변경', removed: 'Proxmox 서버 지움', off: 'Proxmox 쓰지 않음', on: 'Proxmox 다시 씀' })) {
    const row = entry('proxmox_connection_' + event, '2:지점: 2층:10.0.2.5'); assert.equal(row.title, title); assert.deepEqual(row.detail, ['지점: 2층', '10.0.2.5']); }
  assert.deepEqual(entry('proxmox_connection_added', '1:-:10.0.1.5').detail, ['10.0.1.5']);
  assert.deepEqual(entry('desktop_vm_relocated', 'pve-7:pve:101:node2:301:1:2').detail, ['본사 · pve VM 101 → 지점 · node2 VM 301']);
  const failed = entry('registered_hosts_refreshed', 'n2:5:5:proxmox_unreachable'); assert.deepEqual(failed.detail, ['지점']); assert.equal(failed.code, 'proxmox_unreachable'); assert.equal(failed.failure, true);
  assert.deepEqual(entry('registered_hosts_refreshed', 'n2:5:0').detail[0], '지점'); assert.equal(entry('registered_hosts_refreshed', 'n2:5:0').failure, false);
  assert.deepEqual(entry('integration_updated', 'proxmox_token_status:2').detail, ['Proxmox 토큰 상태', '지점']);
  // The rows of one Proxmox read as they did.
  assert.deepEqual(entry('desktop_vm_relocated', 'pve-7:pve:101:node2:301').detail, ['pve 노드 VM 101 → node2 노드 VM 301']); assert.equal(entry('registered_hosts_refreshed', '5:0').detail.length, 1); assert.deepEqual(entry('integration_updated', 'proxmox_sync').detail, ['Proxmox 동기화 상태']);
  for (const [subject, routine] of [['proxmox_sync:2', true], ['proxmox_token_status:16', true], ['proxmox:2', false], ['proxmox_sync:', false]]) assert.equal(routineAudit({ event: 'integration_updated', subject }), routine, subject);
  assert.equal(typeof collect, 'function');
});
test('a backup with several Proxmox servers: names them, those it cannot open and those it does not have', async t => {
  const preview = { createdAt: iso(-D), serverVersion: '1.3.0', origin: 'https://cloud.fixture.example', counts: { accounts: 1, admins: 1, adminNames: ['관리자'], desktops: 3, hosts: 3, assignments: 0 }, proxmox: { configured: true, readable: true, endpoint: 'https://10.0.1.5:8006' }, proxmoxNow: 3, unreadableSecrets: 1, access: { available: false },
    proxmoxConnections: [{ connection: 1, name: '본사', endpoint: 'https://10.0.1.5:8006', readable: true }, { connection: 2, name: null, endpoint: 'https://10.0.2.5:8006', readable: false }] };
  const status = { protocol: 'backup-v1', export: { supported: true }, restore: { supported: true, state: 'idle', blockers: [] }, upload: { state: 'inspected', uploadId: 'u-1', preview },
    last: { restoredAt: iso(-1000), actor: '관리자', backup: { createdAt: iso(-D) }, access: { state: 'kept' }, proxmox: { state: 'error', errorCode: 'proxmox_unreachable' }, proxmoxConnections: [{ connection: 1, name: '본사', state: 'ok' }, { connection: 2, name: '지점', state: 'error', errorCode: 'proxmox_unreachable' }] } };
  const f = await open(t, 'backup', { hash: '#/backup', routes: path => path === '/backup' ? answer(200, status) : null });
  assert.match(f.content.textContent, /2대본사, 10\.0\.2\.5:8006 \(읽을 수 없음\)/); assert.match(f.content.textContent, /지금 연결된 Proxmox는 3대, 백업에는 2대예요/);
  assert.match(f.content.textContent, /복원한 연결 정보를 받지 않는 Proxmox: 지점/); assert.match(f.content.textContent, /2대 가운데 1대는 연결하지 못했어요/);
  // A backup or a server from before says what it said.
  const g = await open(t, 'backup-old', { hash: '#/backup', routes: path => path === '/backup' ? answer(200, { ...status, upload: { ...status.upload, preview: { ...preview, proxmoxConnections: undefined, proxmoxNow: undefined, unreadableSecrets: 0 } }, last: { ...status.last, proxmoxConnections: undefined } }) : null });
  assert.match(g.content.textContent, /Proxmox 연결https:\/\/10\.0\.1\.5:8006/); assert.match(g.content.textContent, /Proxmox가 복원한 연결 정보를 받지 않아요/); assert.doesNotMatch(g.content.textContent, /백업에는/);
});

// Proxmox refuses a token of ours the question when it expires, and the date of a renewal comes only with the pasted block.
test('토큰 갱신: the result has to be pasted, and the window says on which Proxmox to run it', async t => {
  const own = { expirySource: 'configured', expiresAt: iso(20 * D) };
  for (const [name, connections, hash] of [['several', [link(1, '본사', own), link(2, '지점', own)], '#/proxmox/2'], ['one', [link(1, null, own)], '#/proxmox']]) {
    const f = await open(t, 'renew-' + name, { connections, hash, routes: (path, method, body, state) => method === 'PUT' ? (state.connections = state.connections.map(row => path.endsWith('/' + row.connection) ? { ...row, expiresAt: body.expiresAt } : row), answer(200, { proxmoxConnections: state.connections })) : null }), many = name === 'several', n = many ? 2 : 1;
    await f.press(many ? f.detail : f.content, '토큰 갱신');
    const label = f.dialog.querySelector('[name=renewal]').closest('label').textContent; assert.match(label, /^갱신 결과 붙여넣기/); assert.doesNotMatch(f.dialog.textContent, /선택\)|확인하세요/);
    assert.match(f.dialog.textContent, /새 만료일은 Proxmox가 이 서버에 알려 주지 않아요\. Shell에 나온 갱신 결과를 아래에 붙여넣으세요/);
    if (many) { assert.match(f.dialog.textContent, /지점\(https:\/\/10\.0\.2\.5:8006\)의 Proxmox Shell에서 실행/); assert.match(f.dialog.textContent, /다른 Proxmox에서는 갱신되지 않아요/); } else assert.doesNotMatch(f.dialog.textContent, /다른 Proxmox/);
    const before = f.requests.length; await f.submit(); assert.equal(f.error(), '새 만료일은 Proxmox가 이 서버에 알려 주지 않아요.\nShell에 나온 갱신 결과 블록을 붙여넣으세요.'); assert.equal(f.dialog.open, true); assert.equal(f.requests.length, before, 'nothing was sent, not even a check');
    f.type('renewal', renewal({ tokenId: 'multitap-other@pve!broker', expiresAt: '2099-01-01T00:00:00Z' })); await f.submit(); assert.match(f.error(), /현재 연결 계정의 갱신 결과/); assert.equal(f.requests.length, before);
    f.type('renewal', renewal({ tokenId: 'multitap-fixture@pve!broker', expiresAt: '2099-01-01T00:00:00Z' })); await f.submit(); assert.equal(f.dialog.open, false, f.error());
    const put = f.calls.filter(([method]) => method === 'PUT'); assert.deepEqual(put.map(([, path, body]) => [path, body.expiresAt]), [[`/proxmox/connections/${n}`, '2099-01-01T00:00:00.000Z']]);
    assert.equal(f.notice(), 'Proxmox Shell 갱신 결과의 만료일을 저장했어요.'); assert.doesNotMatch((many ? f.detail : f.content).textContent, /Proxmox에서 확인한 값/);
  }
  // A token made by hand that may read its own date: nothing has to be pasted, and a date that stayed is said.
  const f = await open(t, 'renew-told', { connections: [link(1, null, { expiresAt: iso(20 * D) })] }); await f.press(f.content, '토큰 갱신'); assert.match(f.dialog.textContent, /갱신 결과 붙여넣기 \(선택\)/); await f.submit(); assert.match(f.error(), /Proxmox에 있는 만료일이 그대로예요/);
});
test('a refused token: expired only after its date, and then it is renewed; before it, connected again', async t => {
  const refusal = (expiresAt, extra) => ({ state: 'error', errorCode: 'proxmox_permission_denied', expirySource: expiresAt ? 'configured' : 'unknown', expiresAt, ...extra });
  const see = async (name, connections) => { const f = await open(t, 'refused-' + name, { hash: '#/overview', connections }), home = f.content.textContent, banner = f.banner(); await f.go('proxmox'); if (connections.length > 1) { f.rows()[1].dispatchEvent(new f.window.Event('click')); await f.settle(); } const place = connections.length > 1 ? f.detail : f.content, alert = place.querySelector('.pve-connection-card .inline-alert.is-error'); return { f, home, banner, alert, place }; };
  for (const many of [false, true]) {
    const rows = row => many ? [link(1, '본사'), link(2, '지점', row)] : [link(1, null, row)], key = many ? 'many-' : 'one-';
    const past = await see(key + 'past', rows(refusal(iso(-2 * D))));
    assert.match(past.home, /Proxmox 연결 오류토큰이 만료됐어요\.\n‘토큰 갱신’으로 유효기간을 늘리세요/); assert.equal(past.home.match(/만료/g).length, 1, 'said once'); assert.match(past.banner, /Proxmox 토큰 만료일이 지났어요/);
    assert.match(past.alert.textContent, /토큰이 만료됐어요.*갱신한 뒤에도 안 되면 ‘다시 연결’/s); assert.deepEqual(past.f.buttons(past.alert), ['다시 확인', '토큰 갱신', '다시 연결']);
    await past.f.press(past.alert, '토큰 갱신'); assert.ok(past.f.dialog.querySelector('[name=renewal]'));
    // Before its date nobody can say why: deleted, disabled, a wrong secret or a missing right.
    const early = await see(key + 'early', rows(refusal(iso(90 * D)))), none = await see(key + 'none', rows(refusal(null)));
    for (const { home, alert, banner } of [early, none]) { assert.match(home, /요청을 거절했어요/); assert.match(home, /‘다시 연결’로 새 토큰을 받으세요/); assert.match(alert.textContent, /만료일만 늘려서 도움이 되지 않아요/); assert.doesNotMatch(home + alert.textContent + banner, /토큰이 만료됐어요|만료일이 지났/); }
    assert.match(early.alert.textContent, /지워졌거나 사용 중지됐거나, 권한이 없을 수 있어요/); assert.doesNotMatch(early.alert.textContent, /만료됐/); assert.match(none.alert.textContent, /만료됐거나 지워졌거나, 권한이 없을 수 있어요/);
    assert.deepEqual(early.f.buttons(early.alert), ['다시 확인', '다시 연결']);
    // It still works after the date this server knows: renewed in the Shell, and the result was not pasted. Not called expired.
    const well = await see(key + 'well', rows({ expirySource: 'configured', expiresAt: iso(-2 * D) })); assert.match(well.home, /Proxmox 토큰 만료일이 지났어요토큰을 갱신하고 나온 결과를 붙여넣으세요/); assert.equal(well.alert, null); assert.match(well.place.textContent, /만료일 지남/); assert.doesNotMatch(well.home + well.place.textContent + well.banner, /만료됐어요|만료됨/);
  }
  // The first setup has neither of the two buttons: it does not send there.
  const setup = await open(t, 'refused-setup', { connections: [link(1, null, refusal(iso(90 * D)))], edit: inventory => { inventory.onboarding = { stage: 'proxmox', credentialsRequired: false, proxmoxRequired: true, complete: false }; } });
  assert.match(setup.content.querySelector('.inline-alert.is-error').textContent, /Proxmox 토큰 또는 접근 권한을 확인하세요/); assert.doesNotMatch(setup.content.textContent, /다시 연결/);
  const added = await open(t, 'refused-added', { routes: (path, method, body, state) => path === '/proxmox/connections' && method === 'POST' ? (state.connections = [...state.connections, link(3, body.name, refusal(iso(300 * D)))], answer(201, { connection: 3, checked: false, errorCode: 'proxmox_permission_denied', proxmoxConnections: state.connections })) : null });
  await added.press(added.content, 'Proxmox 서버 추가'); added.type('name', '별관'); added.type('secretBlock', block(pasted)); await added.submit(); assert.match(added.notice(), /저장했지만 확인하지 못했어요: 별관\nProxmox가 이 토큰의 요청을 거절했어요/);
});
