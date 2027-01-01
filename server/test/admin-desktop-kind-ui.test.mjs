// The approval of a machine that already is a desktop (server/src/desktop-kind.mjs), as the administrator sees it: which
// desktop it is, whether it is the same one, and what is sent. Actual admin DOM with memory-only answers.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { parseHTML } from 'linkedom';
import { requestCards } from '../admin/js/hosts.js';
import { messages } from '../admin/js/labels.js';
import { t as text } from '../admin/js/i18n.js';

function fixture(t, extra) {
  const previous = { document: globalThis.document, Node: globalThis.Node }, window = parseHTML('<!doctype html><html><body></body></html>');
  globalThis.document = window.document; globalThis.Node = window.Node; t.after(() => Object.assign(globalThis, previous));
  const request = { requestId: 'fixture-request', hostname: 'WORK-PC', machineUuid: 'fixture-machine', version: '1.1.124', status: 'pending', expiresAt: '2099-01-01T00:00:00.000Z', verificationCode: 'ABCD-EFGH', codeDisplay: 'shown', candidates: [], duplicateRequestIds: [], localPcRegistration: { allowed: false, reason: 'host_request_matches_vm' }, sameMachine: null, ...extra };
  const writes = [], dialogs = [], values = { hostRequests: { requests: [request] } };
  const ctx = { state: { user: { id: 'a' }, csrf: 'c', data: { desktops: [] } }, value: key => values[key], resource: key => values[key] ? { value: values[key] } : null, notice() {}, load: async () => {},
    api: async (path, method, body) => { writes.push({ path, body }); return {}; }, modal: (title, fields, action, options) => dialogs.push({ title, fields, action, options }), pageAction: () => ({ check() {} }) };
  const card = () => requestCards(ctx).querySelector('article.request-card'), buttons = () => [...card().querySelectorAll('button')].map(node => node.textContent.trim());
  const open = label => { [...card().querySelectorAll('button')].find(node => node.textContent.trim() === label).click(); return dialogs.at(-1); };
  return { request, writes, dialogs, card, buttons, open, field: (form, name) => form.fields.find(value => value.name === name) };
}
const vm = { node: 'pve-a', vmid: 300, name: 'ACCOUNTING', desktopId: null, hasExistingHost: true };
const pc = { desktopId: 'pc-fixture', name: '회계 PC', kind: 'pc', vmid: null, node: null, hostname: 'OLD-PC', lastSeenAt: '2027-01-01T00:00:00.000Z', online: false, another: false };

test('a local PC that is a VM now: the card names it, and the administrator says that it is the same one', async t => {
  const f = fixture(t, { vmLookup: { state: 'matched', vm }, sameMachine: pc });
  assert.equal(f.card().querySelector('.request-same-hint').textContent, '이미 등록된 데스크톱이에요: 로컬 PC ‘회계 PC’'); assert.deepEqual(f.buttons(), ['확인하고 승인', '거절']);
  const form = f.open('확인하고 승인'), same = f.field(form, 'sameDesktopId');
  assert.equal(same.value, '', 'nothing is chosen for the administrator'); assert.deepEqual(same.options.map(option => option[0]), ['', 'pc-fixture', 'other']);
  assert.match(same.hint, /‘회계 PC’/); assert.match(same.hint, /OLD-PC/); assert.match(same.hint, /마지막 연결/);
  const input = { acknowledgeCode: 'yes', replaceExisting: 'yes' };
  await assert.rejects(form.action({ ...input, sameDesktopId: '' }), { message: messages.host_request_same_desktop_required });
  await assert.rejects(form.action({ ...input, sameDesktopId: 'other' }), { message: text('hosts.sameRefused') });
  assert.deepEqual(f.writes, []);
  f.request.sameMachine = { ...pc, desktopId: 'pc-other' }; await assert.rejects(form.action({ ...input, sameDesktopId: 'pc-fixture' }), { message: messages.host_request_match_changed }); f.request.sameMachine = pc;
  await form.action({ ...input, sameDesktopId: 'pc-fixture' });
  assert.deepEqual(f.writes, [{ path: '/hosts/requests/fixture-request/approve', body: { node: 'pve-a', vmid: 300, serverMatch: true, acknowledgeCode: true, replaceExisting: true, sameDesktopId: 'pc-fixture' } }]);
});
test('the same question for a VM the table knows and for a number typed by hand', async t => {
  const f = fixture(t, { candidates: [{ desktopId: 'pve-300', vmid: 300, name: 'ACCOUNTING', node: 'pve-a', hasExistingHost: true }], vmLookup: { state: 'known' }, sameMachine: pc }), form = f.open('확인하고 승인');
  await form.action({ acknowledgeCode: 'yes', desktopId: 'pve-300', replaceExisting: 'yes', sameDesktopId: 'pc-fixture' });
  assert.deepEqual(f.writes[0].body, { desktopId: 'pve-300', acknowledgeCode: true, replaceExisting: true, sameDesktopId: 'pc-fixture' });
  const g = fixture(t, { vmLookup: { state: 'ambiguous', count: 2 }, sameMachine: { ...pc, desktopId: 'pve-710', kind: 'vm', name: '설계 VM', vmid: 710, node: 'pve-a' } });
  assert.match(g.card().querySelector('.request-same-hint').textContent, /‘설계 VM’ \(VM 710\)/);
  await g.open('직접 입력').action({ acknowledgeCode: 'yes', node: 'pve-b', vmid: '900', replaceExisting: 'yes', sameDesktopId: 'pve-710' });
  assert.deepEqual(g.writes[0].body, { node: 'pve-b', vmid: 900, acknowledgeCode: true, replaceExisting: true, sameDesktopId: 'pve-710' });
});
test('without such a desktop nothing is asked; another desktop under the number is named before it goes', async t => {
  const f = fixture(t, { vmLookup: { state: 'matched', vm: { ...vm, replacesName: '김 대리 PC' } } }), form = f.open('확인하고 승인');
  assert.equal(f.field(form, 'sameDesktopId'), undefined); assert.match(f.field(form, 'replaceExisting').hint, /김 대리 PC/);
  await form.action({ acknowledgeCode: 'yes', replaceExisting: 'yes' }); assert.equal(Object.hasOwn(f.writes[0].body, 'sameDesktopId'), false);
});
test('two Windows names with one identity: nothing is approved while the registered Host is on, and the card says what to do', t => {
  const f = fixture(t, { vmLookup: { state: 'matched', vm }, sameMachine: { ...pc, online: true, another: true } });
  const approve = [...f.card().querySelectorAll('button')].find(node => node.textContent.trim() === '확인하고 승인'); assert.equal(approve.disabled, true);
  assert.match(f.card().querySelector('.request-same-hint').textContent, /Windows 이름만 바꾼 같은 데스크톱이면 그 Host를 잠시 끄고/);
  const g = fixture(t, { vmLookup: { state: 'not_found' }, sameMachine: { ...pc, online: true, another: true }, localPcRegistration: { allowed: false, reason: 'local_pc_uuid_shared', existingDesktopId: 'pc-fixture', existingName: '회계 PC', existingKind: 'pc' } });
  const register = [...g.card().querySelectorAll('button')].find(node => node.textContent.trim() === '로컬 PC로 등록'); assert.equal(register.disabled, true); assert.equal(register.title, messages.local_pc_uuid_shared);
});
test('a registered PC with the same identity: “another one” is refused with the reason', async t => {
  const f = fixture(t, { vmLookup: { state: 'not_found' }, sameMachine: pc, localPcRegistration: { allowed: true, reason: null, existingDesktopId: 'pc-fixture', existingName: '회계 PC', existingKind: 'pc' } });
  const form = f.open('로컬 PC로 등록'), select = f.field(form, 'desktopId'); assert.deepEqual(select.options.map(option => option[0]), ['', 'pc-fixture', 'other']); assert.match(select.hint, /OLD-PC/);
  const input = { name: '회계 PC', acknowledgeCode: 'yes', acknowledgeUnlinked: 'yes', replaceExisting: 'yes' };
  await assert.rejects(form.action({ ...input, desktopId: 'other' }), { message: text('hosts.sameRefused') }); assert.deepEqual(f.writes, []);
  await form.action({ ...input, desktopId: 'pc-fixture' }); assert.equal(f.writes[0].body.desktopId, 'pc-fixture');
});
test('a VM whose Proxmox cannot be read or no longer has it offers to go on as a local PC, beside the approval', async t => {
  const localPcRegistration = { allowed: true, reason: null, existingDesktopId: 'pve-710', existingName: '설계 VM', existingKind: 'vm' }, candidates = [{ desktopId: 'pve-710', vmid: 710, name: '설계 VM', node: 'pve-a', hasExistingHost: true }];
  const f = fixture(t, { candidates, vmLookup: { state: 'unavailable', errorCode: 'proxmox_unreachable' }, localPcRegistration }); assert.deepEqual(f.buttons(), ['확인하고 승인', '로컬 PC로 바꾸기', '거절']);
  assert.match(f.card().querySelector('.request-pc-hint').textContent, /설계 VM/);
  const g = fixture(t, { vmLookup: { state: 'not_found' }, localPcRegistration, sameMachine: { ...pc, kind: 'vm', desktopId: 'pve-710', name: '설계 VM', vmid: 710 } }); assert.deepEqual(g.buttons(), ['직접 입력', '로컬 PC로 바꾸기', '거절']); assert.equal(g.card().querySelector('.request-same-hint'), null);
  const form = g.open('로컬 PC로 바꾸기'); assert.equal(form.title, '로컬 PC로 바꾸기'); assert.equal(g.field(form, 'name').value, '설계 VM');
  await form.action({ name: '설계 VM', acknowledgeCode: 'yes', acknowledgeUnlinked: 'yes', desktopId: 'pve-710', replaceExisting: 'yes' });
  assert.deepEqual(g.writes, [{ path: '/hosts/requests/fixture-request/approve-pc', body: { name: '설계 VM', acknowledgeCode: true, acknowledgeUnlinked: true, desktopId: 'pve-710', replaceExisting: true } }]);
});
test('the dialog says which Host is connected right now and would be replaced', t => {
  const candidate = { desktopId: 'pve-710', vmid: 710, name: '설계 VM', node: 'pve-a', hasExistingHost: true, hostname: 'WORK-PC', online: true };
  const hint = extra => { const f = fixture(t, extra); return f.field(f.open(f.buttons()[0]), 'replaceExisting').hint; };
  const known = { candidates: [candidate], vmLookup: { state: 'known' } }; assert.equal(hint(known), '지금 연결돼 있는 Host: WORK-PC\n교체하면 그 연결이 끊겨요. 복제한 VM의 요청이면 승인하지 마세요.');
  assert.equal(hint({ ...known, candidates: [{ ...candidate, online: false }] }), text('hosts.75') + '\n등록된 Windows 이름: WORK-PC'); assert.equal(hint({ vmLookup: { state: 'not_found' } }), text('hosts.75'));
  assert.equal(hint({ candidates: [candidate, { ...candidate, desktopId: 'pve-711', vmid: 711, hostname: 'SECOND' }, { ...candidate, desktopId: 'pve-712', vmid: 712, online: false }], vmLookup: { state: 'known' } }).split('\n')[0], '지금 연결돼 있는 Host: VM 710 · WORK-PC, VM 711 · SECOND');
  const other = hint({ vmLookup: { state: 'matched', vm: { ...vm, replacesName: '김 대리 PC', hostname: 'OLD', online: true } } }); assert.match(other, /김 대리 PC/); assert.match(other, /지금 연결돼 있는 Host: OLD$/);
});
test('a local PC beside a VM that Proxmox does not show running: registered anew as that PC, and what joins it is named', async t => {
  const localPcRegistration = { allowed: true, reason: null, existingDesktopId: 'pc-fixture', existingName: '회계 PC', existingKind: 'pc', joins: ['VM 300', '둘째'] };
  const f = fixture(t, { candidates: [{ desktopId: 'pve-300', vmid: 300, name: 'VM 300', node: 'pve-a', hasExistingHost: true }], vmLookup: { state: 'unavailable', errorCode: 'proxmox_unreachable' }, sameMachine: pc, localPcRegistration });
  assert.deepEqual(f.buttons(), ['확인하고 승인', '로컬 PC로 등록', '거절']); assert.equal([...f.card().querySelectorAll('button')].some(node => node.disabled), false);
  const form = f.open('로컬 PC로 등록'), joined = form.fields.find(value => value.label === text('hosts.joinsField')); assert.equal(joined.value, 'VM 300, 둘째'); assert.match(joined.hint, /배정과 권한/);
  const input = { name: '회계 PC', acknowledgeCode: 'yes', acknowledgeUnlinked: 'yes', desktopId: 'pc-fixture', replaceExisting: 'yes' };
  f.request.localPcRegistration = { ...localPcRegistration, joins: ['VM 300', '둘째', '셋째'] }; await assert.rejects(form.action(input), { message: messages.host_request_pc_target_changed }); assert.deepEqual(f.writes, []);
  f.request.localPcRegistration = localPcRegistration; await form.action(input); assert.equal(f.writes[0].body.desktopId, 'pc-fixture');
  const g = fixture(t, { vmLookup: { state: 'not_found' }, sameMachine: pc, localPcRegistration: { ...localPcRegistration, joins: undefined } }); assert.equal(g.open('로컬 PC로 등록').fields.some(value => value.label === text('hosts.joinsField')), false);
  // Where the server does not allow it, the VM list still refuses it.
  const h = fixture(t, { candidates: f.request.candidates, vmLookup: { state: 'known' }, sameMachine: pc }); assert.deepEqual(h.buttons(), ['확인하고 승인', '거절']);
});
test('a VM that is off while its Host asks is shown as a copy, not offered', t => {
  const f = fixture(t, { vmLookup: { state: 'copy', vm: { node: 'pve-a', vmid: 300, name: 'OLD-COPY' } }, localPcRegistration: { allowed: true, reason: null } });
  assert.match(f.card().querySelector('.request-match').textContent, /꺼져 있는 VM이에요: VM 300 · OLD-COPY \(pve-a\)/); assert.deepEqual(f.buttons(), ['직접 입력', '로컬 PC로 등록', '거절']);
});
