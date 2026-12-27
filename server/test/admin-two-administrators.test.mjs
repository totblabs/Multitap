import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { loadAdmin } from './admin-ui-harness.mjs';
import { captureAssignmentInput, enrollFixtureHosts } from './fixtures/admin-assignment-input.mjs';

// Two administrators at work: the shipped console of the first against the real server and its database, and the second
// one through the same API. What the first did not touch in a window is never changed by its save.
const origin = 'https://two-administrators.example';
const ids = [101, 102, 103, 104, 105, 106].map(vmid => 'pve-' + vmid);
const clip = (value = false, own = {}) => ({ textToRemote: value, textToLocal: value, filesToRemote: value, filesToLocal: value, ...own });
const devices = (value = false, own = {}) => ({ drives: value, printers: value, usbDevices: value, smartCards: value, serialPorts: value, ...own });
const changedNotice = '그사이 이 배정이 바뀌어 저장하지 않았어요.\n지금 상태를 확인한 뒤 다시 해 주세요.';

async function office(t, name, hash, assigned = {}, prepare = () => {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), tokens = {};
  for (const account of ['first', 'second']) store.addUser({ name: account, role: 'admin', passwordHash: 'fixture-unused-password-hash' });
  for (const account of ['alice', 'bobby']) store.addUser({ name: account, passwordHash: 'fixture-unused-password-hash' });
  store.saveSetting('proxmox_initialized', '1', 'fixture');
  store.syncProxmox(ids.map(id => ({ vmid: Number(id.slice(4)), node: 'fixture-node', name: '업무 ' + id.slice(4), status: 'running' })), 'fixture');
  enrollFixtureHosts(store, ids);
  for (const [account, list] of Object.entries(assigned)) for (const id of list) store.assign(account, id);
  prepare(store);
  for (const account of ['first', 'second']) store.createSession(store.findUser(account), tokenHash(tokens[account] = newToken()), Date.now(), 3600000, 'admin');
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox: { inventory: async () => [] }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = 'http://127.0.0.1:' + server.address().port, ask = globalThis.fetch;
  t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const as = (account, extra = {}) => ({ Cookie: '__Secure-multitap-admin=' + tokens[account], Origin: origin, ...extra });
  // The second administrator, through the API as its own console would.
  const second = async (path, data) => {
    const response = await ask(base + '/api/v1/admin' + path, { method: 'PUT', headers: as('second', { 'Content-Type': 'application/json', 'X-CSRF-Token': vault.csrf(tokens.second) }), body: JSON.stringify(captureAssignmentInput(store, path, data)) });
    assert.equal(response.status, 200, JSON.stringify(await response.clone().json()));
  };
  const page = await loadAdmin(t, 'two-administrators-' + name, null, {}, { hash, respond: (url, options) => ask(base + url, { ...options, headers: as('first', options.headers) }) });
  // The page talks to a real server: wait for what it shows, not for a number of turns.
  const until = async (shown, what) => { for (let i = 0; i < 1000; i++) { if (shown()) return; await new Promise(resolve => setTimeout(resolve, 5)); } assert.fail('never shown: ' + what); };
  const notice = () => document.querySelector('#notice').textContent;
  const said = async (text, what = text) => { await until(() => text instanceof RegExp ? text.test(notice()) : notice() === text, `${what} (said: ${notice()})`); };
  // What stands for an account in the database: its desktops, each with its sharing as [text to the desktop, printers].
  const stored = account => Object.fromEntries(store.userAssignments(store.findUser(account).id).map(row => [row.desktopId, [row.clipboardPolicy.textToRemote, row.devicePolicy.printers]]));
  const press = node => { assert.ok(node, 'a control'); assert.equal(node.disabled, false, node.textContent); node.dispatchEvent(new page.window.Event('click')); };
  const confirm = () => document.querySelector('#modal-form').onsubmit({ preventDefault() {} });
  const batch = (account, assignments) => second('/assignments/batch', { username: account, assignments });
  return { ...page, store, second, batch, until, said, notice, stored, press, confirm, dialogOpen: () => document.querySelector('#modal').open === true };
}
const row = (f, id) => f.content.querySelector(`li.assigned-row[data-desktop="${id}"]`);
const preset = (f, id, key) => f.content.querySelector(`button[data-preset="${key}"][data-vm="${id}"]`);
const person = (f, name) => f.content.querySelector(`#desktop-people li.person-row[data-person="${name}"]`);

test('an account window left open: what another administrator assigned meanwhile stays, whatever this one saves', async t => {
  const f = await office(t, 'account', '#/users/alice', { alice: ['pve-101', 'pve-102'] });
  await f.until(() => row(f, 'pve-102'), 'the window with the two desktops');
  // The second administrator gives alice one more desktop before each save of the first one, whose page does not know.
  await f.batch('alice', [{ desktopId: 'pve-101' }, { desktopId: 'pve-102' }, { desktopId: 'pve-103' }]);
  assert.equal(row(f, 'pve-103'), null, 'the page does not show it');
  f.press(preset(f, 'pve-101', 'all')); await f.said(/^저장했어요\./);
  assert.deepEqual(f.stored('alice'), { 'pve-101': [true, true], 'pve-102': [false, false], 'pve-103': [false, false] }, 'a sharing change');
  await f.until(() => row(f, 'pve-103'), 'the desktop the other one assigned, after the save');
  await f.batch('alice', ids.slice(0, 4).map(desktopId => ({ desktopId })));
  f.press(f.content.querySelector('[data-remove-vm="pve-102"]')); await f.confirm(); await f.said(/배정을 뺐어요/);
  assert.deepEqual(Object.keys(f.stored('alice')), ['pve-101', 'pve-103', 'pve-104'], '빼기 takes away the one it names');
  await f.batch('alice', ['pve-101', 'pve-103', 'pve-104', 'pve-105'].map(desktopId => ({ desktopId })));
  f.click(f.content, '데스크톱 배정');
  document.querySelector('#modal input[data-vm-id="pve-106"]').checked = true; await f.confirm(); await f.said('alice 님에게 데스크톱 1대 배정을 저장했어요.');
  assert.deepEqual(Object.keys(f.stored('alice')), ['pve-101', 'pve-103', 'pve-104', 'pve-105', 'pve-106'], '데스크톱 배정 adds the one that was picked');
  assert.deepEqual(f.stored('alice')['pve-101'], [true, true], 'the sharing of the others is as it was');
});

test("a desktop's window left open: giving somebody this desktop keeps what that account got meanwhile", async t => {
  const f = await office(t, 'desktop', '#/desktops/pve-101', { bobby: ['pve-102'] });
  await f.until(() => f.content.querySelector('#desktop-people'), "the desktop's window");
  await f.batch('bobby', [{ desktopId: 'pve-102', devicePolicy: devices(false, { printers: true }) }, { desktopId: 'pve-103' }]);
  f.click(f.content.querySelector('#desktop-people'), '사용자 배정');
  f.change(document.querySelector('#modal-fields [name=username]'), 'bobby'); await f.confirm(); await f.said('bobby 님에게 업무 101 배정을 저장했어요.');
  assert.deepEqual(f.stored('bobby'), { 'pve-101': [false, false], 'pve-102': [false, true], 'pve-103': [false, false] });
  await f.until(() => person(f, 'bobby'), 'bobby in the list');
  await f.batch('bobby', ids.slice(0, 4).map(desktopId => ({ desktopId })));
  f.press(f.find(person(f, 'bobby'), 'button', '빼기')); await f.confirm(); await f.said(/배정을 뺐어요/);
  assert.deepEqual(Object.keys(f.stored('bobby')), ['pve-102', 'pve-103', 'pve-104']);
});

test('a desktop the page could not show (Proxmox did not have it, and it came back) stays assigned', async t => {
  const there = value => store => store.db.prepare("UPDATE desktops SET pve_available=? WHERE id='pve-102'").run(value);
  const f = await office(t, 'came-back', '#/users/alice', { alice: ['pve-101', 'pve-102'] }, there(0));
  await f.until(() => row(f, 'pve-101'), "alice's window");
  assert.equal(row(f, 'pve-102'), null, 'a desktop that is away is not in the list');
  there(1)(f.store);
  f.press(preset(f, 'pve-101', 'clipboard')); await f.said(/^저장했어요\./);
  assert.deepEqual(f.stored('alice'), { 'pve-101': [true, false], 'pve-102': [false, false] });
});

test('both changed the sharing of one desktop for one account: the second hears it, sees what is there and saves again', async t => {
  const f = await office(t, 'conflict-sharing', '#/users/alice', { alice: ['pve-101', 'pve-102'] });
  await f.until(() => row(f, 'pve-101'), 'the window');
  await f.batch('alice', [{ desktopId: 'pve-101', clipboardPolicy: clip(true), devicePolicy: devices(false) }, { desktopId: 'pve-102' }]);
  assert.equal(preset(f, 'pve-101', 'default').getAttribute('aria-pressed'), 'true', 'the page still shows what it was');
  f.press(preset(f, 'pve-101', 'all')); await f.said(changedNotice);
  assert.deepEqual(f.stored('alice')['pve-101'], [true, false], "the other one's change stands");
  await f.until(() => row(f, 'pve-101').querySelector('.row-text small').textContent === 'VM 101 · 글·그림 복사 양쪽, 파일 양쪽', 'what is there now');
  assert.equal(document.querySelector('#notice').className, 'is-error');
  assert.equal(f.content.querySelector('.saved-mark'), null);
  f.press(preset(f, 'pve-101', 'all')); await f.said(/^저장했어요\./);
  assert.deepEqual(f.stored('alice'), { 'pve-101': [true, true], 'pve-102': [false, false] }, 'saved again');
});

test("a desktop's window: the sharing somebody else changed for the same person is not overwritten, the others' neither", async t => {
  const f = await office(t, 'conflict-people', '#/desktops/pve-101', { alice: ['pve-101'], bobby: ['pve-101'] });
  await f.until(() => person(f, 'bobby'), "the desktop's people");
  await f.second('/desktops/pve-101/permissions', { permissions: [{ username: 'alice', clipboardPolicy: clip(false, { textToRemote: true }), devicePolicy: devices(false) }] });
  f.press(f.content.querySelector('#desktop-people .same-for-all [data-same-preset="all"]')); await f.said(changedNotice);
  assert.deepEqual([f.stored('alice'), f.stored('bobby')], [{ 'pve-101': [true, false] }, { 'pve-101': [false, false] }], 'one request is saved whole or not at all');
  await f.until(() => person(f, 'alice').querySelector('.row-text small').textContent === '공유: 직접 설정 · 글·그림 복사는 데스크톱으로만', 'what is there now');
  f.press(f.content.querySelector('#desktop-people .same-for-all [data-same-preset="all"]')); await f.said(/^저장했어요\./);
  assert.deepEqual([f.stored('alice'), f.stored('bobby')], [{ 'pve-101': [true, true] }, { 'pve-101': [true, true] }]);
});

test('taking away and giving: what somebody else did to the same desktop of the same person is said, and the dialog closes on what is there', async t => {
  const f = await office(t, 'conflict-assign', '#/users/alice', { alice: ['pve-101'] });
  await f.until(() => row(f, 'pve-101'), 'the window');
  // 빼기 is open while the sharing of that assignment is changed.
  f.press(f.content.querySelector('[data-remove-vm="pve-101"]'));
  await f.batch('alice', [{ desktopId: 'pve-101', devicePolicy: devices(true) }]);
  await f.confirm(); await f.said(changedNotice);
  assert.equal(f.dialogOpen(), false, 'the dialog that was about the old state is gone');
  assert.deepEqual(f.stored('alice'), { 'pve-101': [false, true] });
  await f.until(() => preset(f, 'pve-101', 'default').getAttribute('aria-pressed') === 'false', 'what is there now');
  f.press(f.content.querySelector('[data-remove-vm="pve-101"]')); await f.confirm(); await f.said(/배정을 뺐어요/);
  assert.deepEqual(f.stored('alice'), {});
  // 데스크톱 배정 is open while the other one gives the same desktop, with something shared.
  f.click(f.content, '데스크톱 배정');
  document.querySelector('#modal input[data-vm-id="pve-102"]').checked = true;
  await f.batch('alice', [{ desktopId: 'pve-102', clipboardPolicy: clip(true) }]);
  await f.confirm(); await f.said(changedNotice);
  assert.equal(f.dialogOpen(), false); assert.deepEqual(f.stored('alice'), { 'pve-102': [true, false] }, 'its sharing is not set back to 기본');
  await f.until(() => row(f, 'pve-102'), 'the desktop the other one gave');
});

test('both wanted the same: nothing is left to save, and nobody is told of a change', async t => {
  const f = await office(t, 'same-wish', '#/users/alice', { alice: ['pve-101', 'pve-102'] });
  await f.until(() => row(f, 'pve-101'), 'the window');
  await f.batch('alice', [{ desktopId: 'pve-101', clipboardPolicy: clip(true), devicePolicy: devices(true) }]);
  f.press(preset(f, 'pve-101', 'all')); await f.said(/^저장했어요\./);
  assert.deepEqual(f.stored('alice'), { 'pve-101': [true, true] });
  // The window still lists pve-102 only until the save above was read back; a removal the other one was faster with.
  await f.until(() => !row(f, 'pve-102'), 'the list without the desktop the other one took away');
  f.press(f.content.querySelector('[data-remove-vm="pve-101"]'));
  await f.batch('alice', []);
  await f.confirm(); await f.said('alice 님의 업무 101 배정을 뺐어요.');
  assert.deepEqual(f.stored('alice'), {});
  f.click(f.content, '데스크톱 배정'); document.querySelector('#modal input[data-vm-id="pve-103"]').checked = true;
  await f.batch('alice', [{ desktopId: 'pve-103' }]);
  await f.confirm(); await f.said('이미 배정된 상태예요.');
  assert.deepEqual(f.stored('alice'), { 'pve-103': [false, false] });
});

test('a disabled account: what it has is taken away on both pages, and nothing is given or shared anew', async t => {
  const f = await office(t, 'disabled', '#/users/alice', { alice: ['pve-101', 'pve-102'] }, store => store.setUserEnabled('alice', false, 'fixture'));
  await f.until(() => row(f, 'pve-102'), "alice's window");
  for (const node of [f.find(f.content, 'button', '데스크톱 배정'), preset(f, 'pve-101', 'all'), f.content.querySelector('[data-same-preset="all"]')]) assert.equal(node.disabled, true, node.textContent);
  f.press(f.content.querySelector('[data-remove-vm="pve-101"]')); await f.confirm(); await f.said('alice 님의 업무 101 배정을 뺐어요.');
  assert.deepEqual(f.stored('alice'), { 'pve-102': [false, false] });
  f.navigate('desktops'); f.pickVm('pve-102'); await f.until(() => person(f, 'alice'), "the desktop's people");
  assert.equal(f.find(person(f, 'alice'), 'button', '공유 바꾸기').disabled, true);
  // One request that gives something too is refused whole.
  const { id } = f.store.findUser('alice'), from = { clipboardPolicy: clip(), devicePolicy: devices() };
  for (const change of [{ desktopId: 'pve-103', from: null, to: {} }, { desktopId: 'pve-102', from, to: { clipboardPolicy: clip(true), devicePolicy: devices() } }])
    assert.throws(() => f.store.changeAssignments('alice', change.desktopId === 'pve-102' ? [change] : [change, { desktopId: 'pve-102', from, to: null }], 'fixture', id), /user_or_desktop_unavailable/);
  assert.deepEqual(f.stored('alice'), { 'pve-102': [false, false] });
  f.press(f.find(person(f, 'alice'), 'button', '빼기')); await f.confirm(); await f.said('alice 님의 업무 102 배정을 뺐어요.');
  assert.deepEqual(f.stored('alice'), {});
});

test('정보 수정 saves what was changed in it: a role another administrator took away does not come back with the memo, nor an old name with the OS', async t => {
  const f = await office(t, 'forms', '#/users/alice', {}, store => store.updateUser('alice', { role: 'admin' }, 'fixture'));
  const alice = () => { const { role, notes } = f.store.findUser('alice'); return { role, notes }; }, expectedAccountId = f.store.findUser('alice').id;
  const type = (name, value) => { document.querySelector(`#modal-fields [name=${name}]`).value = value; };
  await f.until(() => f.content.querySelector('.account-head'), "alice's window");
  f.click(f.content, '정보 수정');
  await f.second('/users/alice', { expectedAccountId, role: 'user' });
  type('notes', '디자인팀'); await f.confirm();
  assert.equal(f.dialogOpen(), false); assert.deepEqual(alice(), { role: 'user', notes: '디자인팀' });
  f.click(f.content, '정보 수정');
  await f.second('/users/alice', { expectedAccountId, notes: '개발팀' });
  f.change(document.querySelector('#modal-fields [name=role]'), 'admin'); await f.confirm();
  assert.deepEqual(alice(), { role: 'admin', notes: '개발팀' }, 'and the other way round');
  // The names a desktop is shown under are a form of the same kind.
  const desktop = () => { const { name, os, description } = f.store.db.prepare("SELECT name,os,description FROM desktops WHERE id='pve-101'").get(); return { name, os, description }; };
  f.navigate('desktops'); f.pickVm('pve-101'); f.click(f.content, '표시 정보 수정');
  await f.second('/desktops/pve-101', { name: '회계 1', description: '3층' });
  type('os', 'Windows 11 Pro'); await f.confirm();
  assert.deepEqual(desktop(), { name: '회계 1', os: 'Windows 11 Pro', description: '3층' });
  // Nothing changed in it: nothing is sent.
  const sent = f.writes.length;
  f.click(f.content, '표시 정보 수정'); await f.confirm();
  assert.equal(f.dialogOpen(), false); assert.equal(f.writes.length, sent);
});
