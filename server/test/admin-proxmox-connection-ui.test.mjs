// Proxmox 연결 and 홈 when the connection is not well, and another address for the same Proxmox (docs/design-multi-proxmox.md
// chapter 11, items 4, 5, 6 and 9). The console in linkedom; the server side is proxmox-connection.test.mjs and proxmox-address.test.mjs.
import test from 'node:test';
import assert from 'node:assert/strict';
import { iso, loadAdmin, workspaceFixture } from './admin-ui-harness.mjs';

const revision = 'a'.repeat(32), other = 'b'.repeat(32);
const good = { configured: true, state: 'ok', endpoint: 'https://10.0.0.5:8006', tokenId: 'multitap-fixture@pve!broker', revision, tokenMoves: true, checkedAt: iso(-3600000), vmCount: 3, unavailableCount: 0,
  vmAccess: 'all', powerPrivilege: 'granted', consolePrivilege: 'granted', setupScriptSha256: 'ef'.repeat(32) };
// put: answers to PUT /proxmox in turn. sync: what the check finds.
async function open(t, name, { proxmox = {}, hash = '#/proxmox', put = [], sync: found = {}, live = null } = {}) {
  const { user, inventory } = workspaceFixture();
  inventory.proxmox = { ...good, ...proxmox };
  const puts = [], answer = (status, value) => ({ ok: status < 400, status, json: async () => value });
  const f = await loadAdmin(t, 'pve-connection-' + name, user, inventory, { hash, respond: async (url, options) => {
    if (url.endsWith('/proxmox') && options.method === 'PUT') {
      const input = JSON.parse(options.body); puts.push(input);
      const next = put.shift() ?? {};
      if (next.code) return answer(next.status ?? 409, { error: { code: next.code, ...(next.details ? { details: next.details } : {}) } });
      inventory.proxmox = { ...inventory.proxmox, endpoint: input.endpoint, revision: other, ...next.proxmox };
      return answer(200, { proxmox: inventory.proxmox, ...(next.found === undefined ? {} : { found: next.found, total: next.total }) });
    }
    if (live && url.endsWith('/resources')) return answer(200, { protocol: 'admin-resources-v1', server: { cpuPercent: null, memoryUsedBytes: null, memoryTotalBytes: null, uptimeSeconds: 1 }, desktops: [], nodes: [], proxmox: { configured: true, reachable: true }, proxmoxConnection: live });
    if (url.endsWith('/proxmox/sync')) { inventory.proxmox = { ...inventory.proxmox, ...found }; return answer(200, { state: inventory.proxmox.state, count: 3, unavailable: inventory.proxmox.unavailableCount ?? 0, proxmox: inventory.proxmox }); }
    return null;
  } });
  // As a browser: closing the dialog is told afterwards.
  const close = f.dialog.close; f.dialog.close = () => { if (!f.dialog.open) return; close(); setImmediate(() => f.dialog.dispatchEvent(new f.window.Event('close'))); };
  // And an open dialog cannot be opened once more: older browsers throw.
  const show = f.dialog.showModal; f.dialog.showModal = () => { if (f.dialog.open) throw new Error('InvalidStateError'); show(); };
  const card = () => f.content.querySelector('.pve-connection-card'), submit = async () => { f.later(); document.querySelector('#modal-form').dispatchEvent(new f.window.Event('submit')); await f.settle(); };
  const type = (name, value) => { const node = f.dialog.querySelector(`[name=${name}]`); assert.ok(node, name); node.value = value; };
  return { ...f, puts, found, card, submit, type, inventory, notice: () => document.querySelector('#notice').textContent, alert: () => card().querySelector('.inline-alert.is-error'),
    buttons: node => [...node.querySelectorAll('button')].map(value => value.textContent), error: () => document.querySelector('#modal-error').textContent };
}

test('a check that found Proxmox gone: red with its cause and the next step, here and on 홈, and the desktops stay', async t => {
  const broken = { state: 'error', errorCode: 'proxmox_unreachable', unavailableCount: 3, attemptedAt: iso(0) };
  const f = await open(t, 'gone', { sync: broken });
  assert.equal(f.card().querySelector('.panel-head .state-dot').textContent, '연결 오류');
  assert.match(f.alert().textContent, /Proxmox 서버에 연결하지 못했어요\. 켜져 있는지, 주소가 맞는지 확인하세요\./);
  assert.deepEqual(f.buttons(f.alert()), ['다시 확인', '주소 바꾸기']); assert.equal(f.buttons(f.card()).filter(text => text === '주소 바꾸기').length, 1, 'offered once');
  // The toast names the cause once, not every desktop.
  assert.match(f.notice(), /Proxmox 서버에 연결하지 못했어요/); assert.doesNotMatch(f.notice(), /등록된 VM/);
  const last = [...f.card().querySelectorAll('.pve-detail')].find(node => node.querySelector('span').textContent === '마지막 확인');
  assert.equal(last.querySelector('small').textContent, '이때까지 연결됐어요');
  f.navigate('overview'); await f.settle();
  const item = [...f.content.querySelectorAll('.todo-item')].find(node => /Proxmox 연결 오류/.test(node.textContent));
  assert.ok(item, 'on 홈'); assert.match(item.textContent, /켜져 있는지, 주소가 맞는지/); assert.match(f.content.querySelector('.health-line').textContent, /Proxmox 연결 오류/);
  f.navigate('desktops'); await f.settle();
  assert.match(f.content.textContent, /업무 A/); assert.match(f.content.textContent, /Linux 보관/);
});
test('홈 turns red by itself when the rounds in the background find Proxmox gone', async t => {
  const live = { revision, state: 'error', errorCode: 'proxmox_permission_denied', checkedAt: iso(-60000), attemptedAt: iso(0), unavailableCount: 3, certificateFailure: null };
  const f = await open(t, 'live', { hash: '#/overview', live });
  assert.equal(f.requests.some(url => url.endsWith('/proxmox/sync')), false, 'nobody checked');
  assert.match(f.content.querySelector('.todo-panel').textContent, /Proxmox 연결 오류.*이 토큰의 요청을 거절했어요/s); assert.match(f.content.querySelector('.health-line').textContent, /Proxmox 연결 오류/);
  // What was read for another connection says nothing about this one.
  const g = await open(t, 'live-other', { hash: '#/overview', live: { ...live, revision: other } });
  assert.match(g.content.querySelector('.health-line').textContent, /Proxmox 연결됨/);
});
test('a token without the right to see VMs: said as that, and connecting again is offered', async t => {
  const f = await open(t, 'audit', { sync: { state: 'error', errorCode: 'proxmox_audit_missing', vmAccess: 'none', unavailableCount: 3 } });
  assert.match(f.alert().textContent, /VM을 볼 권한\(VM\.Audit\)이 없어요/); assert.deepEqual(f.buttons(f.alert()), ['다시 확인', '다시 연결']);
});
test('a token that sees some VMs, or may not switch them: amber, and it stays connected', async t => {
  const f = await open(t, 'some', { sync: { vmAccess: 'some', powerPrivilege: 'missing' } });
  assert.equal(f.alert(), null);
  assert.match(f.card().querySelector('.panel-head').textContent, /일부 VM만 보임/); assert.doesNotMatch(f.card().querySelector('.panel-head').textContent, /연결됨/);
  const warnings = [...f.card().querySelectorAll('.inline-alert.is-warn')].map(node => node.querySelector('strong').textContent);
  assert.deepEqual(warnings, ['토큰이 일부 VM만 볼 수 있어요', '전원 권한(VM.PowerMgmt)이 없어요']);
  f.navigate('overview'); await f.settle();
  assert.match(f.content.querySelector('.todo-later').textContent, /전원 권한 없음/);
  const whole = await open(t, 'whole');
  assert.equal(whole.card().querySelector('.inline-alert'), null); assert.match(whole.card().querySelector('.panel-head').textContent, /연결됨/);
  // A server that does not say (not asked yet) is not read as missing.
  const unknown = await open(t, 'unknown', { proxmox: { vmAccess: 'unknown', powerPrivilege: 'unknown' } });
  assert.equal(unknown.card().querySelector('.inline-alert'), null);
});
test('a wrong clock is told as the clock, never as a changed certificate', async t => {
  for (const fingerprint of ['AA:'.repeat(31) + 'AA', '']) {
    const f = await open(t, 'clock' + fingerprint.length, { proxmox: { fingerprint }, sync: { state: 'error', errorCode: 'proxmox_clock_wrong', certificateFailure: { kind: 'clock', since: iso(-1000), lastAt: iso(0) }, unavailableCount: 3 } });
    assert.equal(f.content.querySelector('.pin-changed-alert'), null);
    assert.equal(f.alert().querySelector('strong').textContent, '시계가 맞지 않아 Proxmox에 연결하지 못해요'); assert.match(f.alert().textContent, /Multitap 서버의 날짜와 시간을 맞추세요/);
    assert.doesNotMatch(f.content.textContent, /인증서가 바뀌었어요/);
    f.navigate('overview'); await f.settle();
    assert.match(f.content.querySelector('.todo-panel').textContent, /시계가 맞지 않아 Proxmox에 연결하지 못해요/);
  }
});

test('another address: one field, the token goes along, and how many desktops were found is said', async t => {
  const f = await open(t, 'address', { put: [{ found: 3, total: 3 }] });
  f.click(f.card(), '주소 바꾸기');
  assert.equal(f.dialog.open, true); assert.equal(f.dialog.querySelector('[name=secret]'), null);
  assert.equal(f.dialog.querySelector('[name=endpoint]').value, 'https://10.0.0.5:8006');
  // The same address again is no change.
  await f.submit(); assert.equal(f.puts.length, 0); assert.match(f.error(), /지금 주소와 같아요/);
  f.type('endpoint', ' https://10.0.0.9:8006/ '); await f.submit();
  assert.deepEqual(f.puts, [{ endpoint: 'https://10.0.0.9:8006/', tokenId: good.tokenId, revision }]);
  assert.equal(f.dialog.open, false); assert.match(f.notice(), /3대 중 3대를 찾았어요/);
  assert.match(f.card().querySelector('.panel-head').textContent, /10\.0\.0\.9/);
});
test('a public certificate: the secret is asked for with the new address', async t => {
  const f = await open(t, 'secret', { proxmox: { tokenMoves: false }, put: [{ found: 3, total: 3 }] });
  f.click(f.card(), '주소 바꾸기'); f.type('endpoint', 'https://pve2.example.com:8006'); f.type('secret', 'typed-again-fixture'); await f.submit();
  assert.deepEqual(f.puts, [{ endpoint: 'https://pve2.example.com:8006', tokenId: good.tokenId, secret: 'typed-again-fixture', revision }]);
});
test('desktops that are not at the new address are named before anything is saved', async t => {
  const details = { found: 1, total: 3, confirm: 'c'.repeat(32), missing: [{ id: 'pve-101', name: '업무 A', reason: 'gone' }, { id: 'pve-170', name: '업무 B', reason: 'several' }] };
  const refused = { code: 'proxmox_address_some_missing', details };
  const f = await open(t, 'missing', { put: [refused, { found: 1, total: 3 }] });
  f.click(f.card(), '주소 바꾸기'); f.type('endpoint', 'https://10.0.0.9:8006'); await f.submit();
  assert.equal(f.dialog.open, true); assert.match(document.querySelector('#modal-title').textContent, /데스크톱 2대를 찾지 못했어요/);
  const text = f.dialog.querySelector('.modal-description').textContent;
  assert.match(text, /3대 중 1대를 찾았어요/); assert.match(text, /업무 A \(새 주소에 없음\)/); assert.match(text, /업무 B \(같은 VM이 여럿\)/);
  assert.equal(f.puts.length, 1);
  await f.submit();
  assert.deepEqual(f.puts[1], { endpoint: 'https://10.0.0.9:8006', tokenId: good.tokenId, revision, confirmMissing: details.confirm });
  assert.equal(f.dialog.open, false); assert.match(f.notice(), /3대 중 1대를 찾았어요/);
  // Closed without an answer: nothing more is sent.
  const g = await open(t, 'missing-closed', { put: [refused] });
  g.click(g.card(), '주소 바꾸기'); g.type('endpoint', 'https://10.0.0.9:8006'); await g.submit();
  document.querySelector('#modal-cancel').onclick(); await g.settle();
  assert.equal(g.puts.length, 1); assert.equal(g.dialog.open, false); assert.match(g.card().querySelector('.panel-head').textContent, /10\.0\.0\.5/);
});
test('another machine at the place of a desktop: no "그래도 바꾸기", and what to do first is said', async t => {
  const missing = [...[1, 2, 3, 4, 5, 6].map(n => ({ id: 'pve-10' + n, name: '업무 ' + n, reason: 'other' })), { id: 'pve-170', name: '설계', reason: 'off' }, { id: 'pve-171', name: '회계', reason: 'gone' }];
  const f = await open(t, 'blocked', { put: [{ code: 'proxmox_address_some_missing', details: { found: 1, total: 9, missing } }] });
  f.click(f.card(), '주소 바꾸기'); f.type('endpoint', 'https://10.0.0.9:8006'); await f.submit();
  assert.equal(document.querySelector('#modal-title').textContent, '주소 바꾸기', 'the address can be corrected and sent again');
  assert.deepEqual(f.error().split('\n'), ['업무 1, 업무 2, 업무 3, 업무 4, 업무 5 외 1대: 새 주소에서 다른 VM이 그 VM ID를 써요. Host를 삭제하거나 VM을 되돌리세요.', '설계: 새 주소의 VM은 꺼져 있는 사본이에요. Host가 연결된 원래 VM을 끄세요.', '그 뒤에 다시 하세요. 바꾼 것은 없어요.']);
  assert.equal(f.puts.length, 1);
});
test('Proxmox answers and its VMs do not: the node is named, not the address', async t => {
  const f = await open(t, 'node', { sync: { state: 'error', errorCode: 'proxmox_vms_unread', unavailableCount: 3, attemptedAt: iso(0) } });
  assert.match(f.alert().textContent, /VM이 있는 노드가 켜져 있는지 확인하세요/); assert.deepEqual(f.buttons(f.alert()), ['다시 확인']);
});
test('why an address was not taken is said in the dialog', async t => {
  for (const [code, text] of [['proxmox_address_no_desktops', /등록된 데스크톱을 하나도 찾지 못해/], ['proxmox_certificate_error', /새 주소의 인증서를 확인하지 못했어요\. 토큰은 보내지 않았어요.*다시 연결/s], ['proxmox_connection_changed', /다른 관리자가 Proxmox 연결을 바꿨어요/], ['proxmox_unreachable', /Proxmox 서버에 연결하지 못했어요/], ['proxmox_clock_wrong', /Multitap 서버와 Proxmox 서버의 시간을 맞추세요/]]) {
    const f = await open(t, 'refused-' + code, { put: [{ code, status: code.startsWith('proxmox_address') || code.endsWith('changed') ? 409 : 502 }] });
    f.click(f.card(), '주소 바꾸기'); f.type('endpoint', 'https://10.0.0.9:8006'); await f.submit();
    assert.equal(f.dialog.open, true, code); assert.match(f.error(), text, code);
  }
});
test('a save names the connection the page showed; an older server that gives none gets none', async t => {
  const f = await open(t, 'revision');
  const save = async g => { g.content.querySelector('.pve-raw-form').dispatchEvent(new g.window.Event('submit')); await g.settle(); await g.submit(); };
  await save(f); assert.equal(f.puts[0].revision, revision);
  const old = await open(t, 'no-revision', { proxmox: { revision: undefined } });
  await save(old); assert.equal(Object.hasOwn(old.puts[0], 'revision'), false);
  // Another administrator was first: nothing is claimed as saved.
  const late = await open(t, 'late', { put: [{ code: 'proxmox_connection_changed' }] });
  await save(late); assert.match(late.error(), /다른 관리자가 Proxmox 연결을 바꿨어요/); assert.doesNotMatch(late.error(), /저장했지만/);
});
test('a pasted connection of the same Proxmox at another address goes the same way', async t => {
  const details = { found: 2, total: 3, confirm: 'd'.repeat(32), missing: [{ id: 'pve-102', name: 'Linux 보관', reason: 'gone' }] };
  const f = await open(t, 'pasted', { put: [{ code: 'proxmox_address_some_missing', details }, { found: 2, total: 3 }] });
  const block = { endpoint: 'https://10.0.0.9:8006', tokenId: 'multitap-new@pve!broker', secret: 'fixture-only-secret', ca: '' };
  const input = f.content.querySelector('.connection-import');
  input.value = 'MULTITAP-CONNECTION-V1:' + Buffer.from(JSON.stringify(block)).toString('base64') + 'END-MULTITAP-CONNECTION';
  f.click(f.content.querySelector('#shell-setup'), '연결하기'); await f.settle();
  assert.match(document.querySelector('#modal-title').textContent, /Proxmox 연결 바꾸기/); await f.submit();
  assert.match(f.dialog.textContent, /Linux 보관 \(새 주소에 없음\)/); await f.submit();
  assert.deepEqual(f.puts.map(value => value.confirmMissing), [undefined, details.confirm]); assert.equal(f.dialog.open, false);
  assert.doesNotMatch(f.content.querySelector('.import-status').textContent, /바꾸지 않았어요/); assert.match(f.notice(), /3대 중 2대를 찾았어요/);
});
test('a save whose check fails is not called done', async t => {
  const f = await open(t, 'saved-unchecked');
  f.content.querySelector('.pve-raw-form').dispatchEvent(new f.window.Event('submit')); await f.settle();
  Object.assign(f.found, { state: 'error', errorCode: 'proxmox_permission_denied', unavailableCount: 3 });
  await f.submit();
  assert.equal(f.puts.length, 1); assert.equal(f.dialog.open, true); assert.match(f.error(), /저장했지만 확인에 실패했어요.*이 토큰의 요청을 거절했어요/s);
  // Said again from there: the connection this page saved itself is not another administrator's.
  Object.assign(f.found, { state: 'ok', errorCode: null, unavailableCount: 0 });
  await f.submit();
  assert.equal(f.puts[1].revision, other); assert.equal(f.dialog.open, false);
});
