// The console before the real server with real HTTPS fakes of several Proxmox servers: every press goes through the routes of
// admin-proxmox.mjs, host-requests.mjs and vm-link.mjs and back into the page. The stand-in of admin-several-proxmox-ui.test.mjs
// says what the page does with an answer; this one that the two speak of the same fields.
import test from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin } from './admin-ui-harness.mjs';
import { block, cellText, renewal } from './admin-several-proxmox-harness.mjs';
import { pasted, several } from './fixtures/connections-admin.mjs';
import { machineUuid } from './helpers/several-proxmox.mjs';
import { people, somePc } from './helpers/machines.mjs';
import { addPcDesktop } from '../src/desktop-kind.mjs';
import { newToken } from '../src/security.mjs';

// The page of an administrator who is signed in to the server of `world`.
async function page(t, name, world, hash = '#/proxmox') {
  const native = globalThis.fetch, calls = [], refusals = []; let base, cookie, pending = 0;
  // The cookie of `call` stands for the one a browser keeps; every other header is what the page sends.
  globalThis.fetch = (url, options) => { base = new URL(url).origin; cookie = options.headers.Cookie; return native(url, options); }; await world.call('/session'); globalThis.fetch = native;
  const f = await loadAdmin(t, 'real-' + name, {}, {}, { hash, respond: async (url, options) => {
    // What this test itself asks, through `call` too, is no request of the page.
    if (!url.startsWith('/')) return native(url, options);
    const path = url.replace('/api/v1/admin', ''), method = options.method ?? 'GET'; pending++;
    try {
      const answer = await native(base + url, { method, body: options.body, headers: { ...options.headers, Cookie: cookie, ...(method === 'GET' ? {} : { Origin: 'https://connection-tests.example' }) } }), value = await answer.json();
      // Who is connected is said by the fixture (proxmox-node.mjs `connected`): there is no channel the list of the Hosts could look at.
      if (path === '/hosts') for (const host of value.hosts) host.connected ||= world.connected.has(host.desktopId);
      if (method !== 'GET' && !/\/(sync|status)$/.test(path)) calls.push([method, path, answer.status]); if (!answer.ok) refusals.push([method, path, answer.status, value.error?.code]);
      return { ok: answer.ok, status: answer.status, json: async () => value };
    } finally { pending--; }
  } });
  const show = f.dialog.showModal, close = f.dialog.close; f.dialog.showModal = () => { if (f.dialog.open) throw new Error('InvalidStateError'); show(); };
  f.dialog.close = () => { if (!f.dialog.open) return; close(); setImmediate(() => f.dialog.dispatchEvent(new f.window.Event('close'))); };
  // Until nothing is under way any more: an answer may be the reason of the next request.
  const rest = async () => { for (let quiet = 0, end = performance.now() + 20000; quiet < 3;) { assert.ok(performance.now() < end, 'the page never came to rest'); await f.settle(); await new Promise(resolve => setTimeout(resolve, 5)); quiet = pending ? 0 : quiet + 1; } };
  await rest();
  const detail = () => document.querySelector('#detail');
  return { ...f, calls, refusals, rest, detail, buttons: node => [...node.querySelectorAll('button')].map(value => value.textContent), rows: () => [...f.content.querySelectorAll('tr[data-proxmox]')].map(cellText),
    press: async (scope, text) => { f.click(scope, text); await rest(); }, submit: async () => { f.later(); document.querySelector('#modal-form').dispatchEvent(new f.window.Event('submit')); await rest(); },
    type: (field, value) => { const node = f.dialog.querySelector(`[name=${field}]`); assert.ok(node, field); if (node.localName === 'select') f.change(node, value); else node.value = value; },
    go: async place => { f.navigate(place); await rest(); }, again: async () => { document.querySelector('#refresh').dispatchEvent(new f.window.Event('click')); await rest(); },
    error: () => document.querySelector('#modal-error').textContent, notice: () => document.querySelector('#notice').textContent };
}
const codeOf = fake => block(pasted(fake));
// A local PC whose machine is a VM of one of the fakes.
function pcOf(store, name, uuid) {
  const id = store.transaction(() => addPcDesktop(store, 'pc-' + name.length + '0000000-0000-4000-8000-000000000001', name, Date.now())), host = 'host-' + id, actor = store.findUser('admin').id;
  store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at,last_seen_at) VALUES(?,?,?,?,?,?,?,?)').run(host, id, 'hash-' + id, 'PC-' + name.length, uuid, '1.1.124', Date.now(), Date.now());
  store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(id, host, uuid, Date.now(), actor); store.assign('alice', id, 'fixture'); return id;
}

test('one connection, a second one through the page, its name, not used and used again, a new token, and away', async t => {
  const world = await several(t, { connected: 1 }), { fakes } = world, f = await page(t, 'life', world);
  assert.ok(f.content.querySelector('.pve-connection-card')); await f.press(f.content, 'Proxmox 서버 추가');
  f.type('firstName', '본사'); f.type('name', '지점'); f.type('secretBlock', codeOf(fakes[1])); await f.submit();
  assert.equal(f.error(), ''); assert.equal(f.dialog.open, false); assert.deepEqual(world.numbers(), [1, 2]); assert.match(f.detail().textContent, /지점/);
  assert.deepEqual(f.rows().map(row => [row[1], row[3]]), fakes.map(fake => ['연결됨', fake.settings().endpoint]));
  // The same address once more: its token, over the one that was shown.
  await f.press(f.content, 'Proxmox 서버 추가'); f.type('name', '또'); f.type('secretBlock', codeOf(fakes[1])); await f.submit();
  assert.match(f.dialog.textContent, /이미 연결한 Proxmox예요: 지점/); await f.press(f.dialog, '토큰 바꾸기'); if (f.dialog.open) await f.submit(); assert.equal(f.dialog.open, false, f.error()); assert.deepEqual(world.numbers(), [1, 2]);
  await f.press(f.detail(), '이름 바꾸기'); f.type('name', '부산'); await f.submit(); assert.match(f.detail().textContent, /부산/); assert.equal((await world.entry(2)).name, '부산');
  await f.press(f.detail(), '쓰지 않음'); await f.submit(); assert.equal((await world.entry(2)).off, true); assert.match(f.detail().textContent, /쓰지 않는 Proxmox예요/); assert.equal(f.rows()[1][1], '쓰지 않음');
  await f.press(f.detail(), '다시 쓰기'); assert.equal((await world.entry(2)).off, false); assert.equal(f.rows()[1][1], '연결됨');
  await f.press(f.detail(), 'Proxmox 서버 지우기'); await f.submit(); assert.equal(f.error(), ''); assert.deepEqual(world.numbers(), [1]); assert.match(f.notice(), /지웠어요: 부산/); assert.ok(f.content.querySelector('.pve-connection-card'));
  assert.deepEqual(f.calls.map(([method, path, status]) => `${method} ${path} ${status}`), ['POST /proxmox/connections 201', 'POST /proxmox/connections 409', 'PUT /proxmox/connections/2 200', 'PUT /proxmox/connections/2 200', 'PUT /proxmox/connections/2 200', 'PUT /proxmox/connections/2 200', 'DELETE /proxmox/connections/2 200']);
  assert.deepEqual(f.refusals, [['POST', '/proxmox/connections', 409, 'proxmox_already_connected']]);
  assert.equal(JSON.stringify(f.content.innerHTML).includes(fakes[1].secret), false);
});
test('the same Proxmox behind another address is asked about; one that does not answer is kept and named', async t => {
  const world = await several(t, { count: 3, connected: 1 }), { fakes } = world; for (const [vmid, vm] of fakes[0].vms) fakes[1].vms.set(vmid, { ...vm });
  const f = await page(t, 'same', world); await f.press(f.content, 'Proxmox 서버 추가'); f.type('firstName', '본사'); f.type('name', '별관'); f.type('secretBlock', codeOf(fakes[1])); await f.submit();
  assert.match(f.dialog.textContent, /이미 연결한 Proxmox 같아요/); assert.match(f.dialog.textContent, /VM 2개 가운데 2개/); await f.press(f.dialog, '그래도 추가'); if (f.dialog.open) await f.submit(); assert.deepEqual(world.numbers(), [1, 2], f.error());
  await fakes[2].set('refused'); await f.press(f.content, 'Proxmox 서버 추가'); f.type('name', '창고'); f.type('secretBlock', codeOf(fakes[2])); await f.submit();
  assert.deepEqual(world.numbers(), [1, 2, 3], f.error()); assert.match(f.notice(), /저장했지만 확인하지 못했어요: 창고/); assert.equal(f.rows()[2][1], '연결 오류'); await f.go('overview'); assert.match(f.content.textContent, /창고 · Proxmox 연결 오류/);
});
test('a local PC that is a VM is offered and linked, and a desktop whose VM moved is found in the other Proxmox', async t => {
  const world = await several(t, {}), { fakes, store, ids } = world; fakes[1].vms.set(300, { ...fakes[1].vms.get(100), uuid: somePc, name: 'ACCOUNTING' }); const pc = pcOf(store, '회계 PC', somePc), name = store.desktopName(ids(1, 101)); world.connected.add(pc);
  // VM 101 of the first one was moved to the second one, where its number was in use.
  fakes[1].vms.set(401, { ...fakes[0].vms.get(101) }); fakes[0].vms.delete(101);
  const f = await page(t, 'link', world, '#/overview'); await f.again();
  const item = [...f.content.querySelectorAll('.todo-item')].find(node => /로컬 PC/.test(node.textContent)); assert.ok(item, f.content.textContent); assert.match(item.textContent, /1대는 지점의 VM이에요/);
  await f.press(item, 'Proxmox에 연결하기'); assert.match(f.dialog.textContent, /VM 300 · ACCOUNTING \(지점 · pve\)/); await f.press(f.dialog, 'Proxmox에 연결하기');
  const linked = store.db.prepare('SELECT id,name,pve_conn,pve_vmid,former_id FROM desktops WHERE pve_machine_uuid=?').get(somePc); assert.deepEqual({ ...linked }, { id: 'pve-300', name: '회계 PC', pve_conn: 2, pve_vmid: 300, former_id: pc }); assert.deepEqual(people(store, 'pve-300').map(row => row.username), ['alice']);
  if (f.dialog.open) { f.dialog.close(); await f.rest(); }
  await f.go('desktops'); f.pickVm(ids(1, 101)); await f.rest(); await f.press(f.detail(), 'Proxmox에서 찾기'); assert.match(f.dialog.textContent, /VM 401 · .*\(지점 · pve\)/); await f.press(f.dialog, '연결하기');
  const moved = store.db.prepare('SELECT id,name,pve_conn,pve_vmid FROM desktops WHERE pve_machine_uuid=?').get(machineUuid(1, 101)); assert.deepEqual([moved.name, moved.pve_conn, moved.pve_vmid], [name, 2, 401], f.error() + f.dialog.textContent); assert.match(f.detail().textContent, /Proxmox지점/);
});
test('a VM was moved and its old one is off: nobody turns that one on, and the one that runs is found and linked', async t => {
  const world = await several(t, {}), { fakes, store, ids, server } = world, id = ids(1, 101), old = fakes[0].vms.get(101); fakes[1].vms.set(401, { ...old, status: 'running' }); old.status = 'stopped'; world.connected.add(id);
  let now = Date.now(); server.relay.vmTwins.now = () => now; const f = await page(t, 'elsewhere', world, '#/desktops/' + id), power = () => f.buttons(f.detail()).filter(text => ['켜기', '다시 시작', '끄기'].includes(text)), problems = () => [...f.detail().querySelectorAll('[data-problem]')].map(node => node.getAttribute('data-problem'));
  // Off since a moment: its Host may still be heard. Known after a minute.
  assert.deepEqual(power(), ['켜기']); assert.deepEqual(problems(), []); now += 61000; await f.again(); await f.again();
  assert.deepEqual(problems(), ['runs-elsewhere']); assert.match(f.detail().textContent, /Host는 연결됐는데 이 VM은 꺼져 있어요/); assert.deepEqual(power(), []);
  await f.press(f.detail(), 'Proxmox에서 찾기'); assert.match(f.dialog.textContent, /VM 401 · .*\(지점 · pve\)/); await f.press(f.dialog, 'Proxmox에 연결하기');
  const row = store.db.prepare('SELECT pve_conn,pve_vmid FROM desktops WHERE id=?').get(id); assert.deepEqual({ ...row }, { pve_conn: 2, pve_vmid: 401 }, f.error() + f.dialog.textContent); assert.match(f.notice(), /옛 VM이 본사에 남아 있으면 켜지 말고/);
  assert.deepEqual(problems(), []); assert.deepEqual(power(), ['다시 시작', '끄기']); assert.match(f.detail().textContent, /Proxmox지점/); assert.equal(old.status, 'stopped');
});
test('two VMs that changed their numbers change places with one press, once both are on', async t => {
  // While one of them is off the server leaves both where they are; switched on, its next look comes a minute later.
  const world = await several(t, {}), { fakes, store, ids } = world, [a, b] = [fakes[0].vms.get(100), fakes[0].vms.get(101)], [first, second] = [ids(1, 100), ids(1, 101)]; b.status = 'stopped'; fakes[0].vms.set(100, b); fakes[0].vms.set(101, a);
  const f = await page(t, 'swap', world, '#/desktops/' + first); await f.press(f.detail(), 'Proxmox에서 찾기'); assert.match(f.dialog.textContent, /번호가 서로 바뀌었으면/);
  const at = id => store.db.prepare('SELECT pve_vmid FROM desktops WHERE id=?').get(id).pve_vmid; await f.press(f.dialog, '서로 바꾸기'); assert.match(f.dialog.textContent, /바꾸지 않았어요/); assert.deepEqual([at(first), at(second)], [100, 101]); f.dialog.close(); await f.rest();
  b.status = 'running'; await f.press(f.detail(), 'Proxmox에서 찾기'); await f.press(f.dialog, '서로 바꾸기'); assert.deepEqual([at(first), at(second)], [101, 100], f.dialog.textContent); assert.equal(f.dialog.open, false);
});
test('removing a Proxmox with desktops: one is found elsewhere, one stays as a local PC, then it goes', async t => {
  const world = await several(t, {}), { fakes, store, ids } = world; fakes[0].vms.set(500, { ...fakes[1].vms.get(100) }); const [first, second] = [ids(2, 100), ids(2, 101)];
  const f = await page(t, 'remove', world, '#/proxmox/2'); await f.press(f.detail(), 'Proxmox 서버 지우기'); const left = id => f.dialog.querySelector(`[data-left="${id}"]`);
  assert.equal(f.dialog.querySelectorAll('[data-left]').length, 2); await f.press(left(first), '다른 Proxmox에서 찾기'); assert.match(f.dialog.textContent, /VM 500/); await f.press(f.dialog, '연결하기');
  const now = store.db.prepare('SELECT pve_conn,pve_vmid FROM desktops WHERE pve_machine_uuid=?').get(machineUuid(2, 100)); assert.deepEqual({ ...now }, { pve_conn: 1, pve_vmid: 500 }, f.error());
  assert.ok(left(second), f.dialog.textContent); await f.press(left(second), '로컬 PC로 남기기'); await f.submit(); assert.equal(store.db.prepare('SELECT count(*) AS n FROM desktops WHERE former_id=?').get(second).n, 1, f.error());
  assert.match(f.dialog.textContent, /연결만 지워요/); await f.submit(); assert.deepEqual(world.numbers(), [1], f.error()); assert.match(f.notice(), /지웠어요: 지점/);
});
test('a new Host: found in the second Proxmox and approved there; one that carries on a desktop the administrator names', async t => {
  const world = await several(t, {}), { fakes, store, server, ids } = world, base = `http://127.0.0.1:${server.address().port}/api/v1/hosts/requests`;
  const host = async (uuid, hostname) => { const input = { requestKey: newToken(), hostname, machineUuid: uuid, version: '1.1.124' }, headers = { 'Content-Type': 'application/json', 'X-Multitap-Host-Request-Code': 'v1' }, answer = await fetch(base, { method: 'POST', headers, body: JSON.stringify(input) }); assert.equal(answer.status, 201); const { requestId } = await answer.json();
    return { requestId, hear: async () => (await fetch(base + '/status', { method: 'POST', headers, body: JSON.stringify({ requestId, requestKey: input.requestKey }) })).json() }; };
  // VM 101 of the first one was restored as a new machine: nobody's desktop, until the administrator says whose.
  const old = ids(1, 101), fresh = 'b7654321-89ab-4def-8123-0123456789ab'; fakes[0].vms.get(101).uuid = fresh; store.assign('alice', old, 'fixture'); fakes[1].vms.set(300, { ...fakes[1].vms.get(100), uuid: somePc, name: 'NEW' });
  const asked = [await host(somePc, 'DESKTOP-NEW'), await host(fresh, 'DESKTOP-RESTORED')], f = await page(t, 'approve', world, '#/desktops'), card = text => [...f.content.querySelectorAll('.request-card')].find(node => node.textContent.includes(text));
  for (let n = 0; n < 20 && !/NEW \(지점/.test(f.content.textContent); n++) await f.again();
  assert.match(card('DESKTOP-NEW').textContent, /VM 300 · NEW \(지점 · pve\)/); assert.match(card('DESKTOP-RESTORED').textContent, /VM 101 · .*\(본사 · pve\)/);
  const approve = async (name, more) => { await f.press(card(name), '확인하고 승인'); f.dialog.querySelector('input[type=checkbox]').checked = true; more?.(); await f.submit(); assert.equal(f.error(), ''); };
  await approve('DESKTOP-NEW'); assert.equal((await asked[0].hear()).status, 'approved'); assert.deepEqual({ ...store.db.prepare('SELECT id,pve_conn,pve_vmid FROM desktops WHERE pve_machine_uuid=?').get(somePc) }, { id: 'pve-300', pve_conn: 2, pve_vmid: 300 });
  await approve('DESKTOP-RESTORED', () => { f.type('replaceExisting', 'yes'); f.type('previousDesktopId', old); }); assert.equal((await asked[1].hear()).status, 'approved');
  const row = store.db.prepare('SELECT id,pve_conn,pve_vmid FROM desktops WHERE pve_machine_uuid=?').get(fresh); assert.deepEqual({ ...row }, { id: old, pve_conn: 1, pve_vmid: 101 }); assert.deepEqual(people(store, old).map(row => row.username), ['alice']);
});
test('a renewal reaches the server only with what the Shell printed, and a refused token is called expired only after its date', async t => {
  const world = await several(t, {}), { fakes } = world, day = 86400000, date = days => new Date(Date.now() + days * day).toISOString();
  // As every real Proxmox does: a token may not read its own expiry, and the list of users is empty for it.
  for (const fake of fakes) fake.answer = (seen, _req, res) => { if (!seen.what.startsWith('access/users')) return false; const list = seen.what === 'access/users'; res.writeHead(list ? 200 : 403, { 'Content-Type': 'application/json' }); res.end(JSON.stringify({ data: list ? [] : null })); return true; };
  const f = await page(t, 'renew', world, '#/proxmox/2'); assert.match(f.detail().textContent, /토큰 만료일을 몰라요/); const { tokenId } = fakes[1].settings();
  await f.press(f.detail(), '토큰 갱신'); assert.match(f.dialog.textContent, new RegExp('지점\\(' + fakes[1].settings().endpoint)); const before = f.calls.length; await f.submit(); assert.match(f.error(), /Proxmox가 이 서버에 알려 주지 않아요/); assert.equal(f.calls.length, before);
  const renew = async days => { if (!f.dialog.open) await f.press(f.detail(), '토큰 갱신'); f.type('renewal', renewal({ tokenId, expiresAt: date(days).replace(/\.\d+Z/, 'Z') })); await f.submit(); };
  await renew(365); assert.equal(f.dialog.open, false, f.error()); assert.match(f.notice(), /Shell 갱신 결과의 만료일을 저장했어요/); let entry = await world.entry(2); assert.deepEqual([entry.expirySource, entry.expiresAt.slice(0, 10)], ['configured', date(365).slice(0, 10)]); assert.match(f.detail().textContent, /365일 남음/); assert.equal((await world.entry(1)).expiresAt, null);
  await fakes[1].set('denied'); await f.press(f.detail(), '새로고침'); assert.match(f.detail().textContent, /지워졌거나 사용 중지됐거나, 권한이 없을 수 있어요/); assert.doesNotMatch(f.detail().textContent, /만료됐/);
  await renew(-1); assert.match(f.error(), /갱신 결과는 저장했지만.*토큰이 만료됐어요/s); f.dialog.close(); await f.rest(); assert.match(f.detail().querySelector('.inline-alert.is-error').textContent, /토큰이 만료됐어요/);
  await fakes[1].set('ok'); await f.press(f.detail().querySelector('.inline-alert.is-error'), '토큰 갱신'); await renew(365); assert.equal(f.dialog.open, false, f.error()); entry = await world.entry(2); assert.equal(entry.state, 'ok'); assert.equal(f.detail().querySelector('.inline-alert.is-error'), null);
});
test('every page of the console with one and with two: nothing is refused, and what they say of a Proxmox', async t => {
  for (const connected of [1, 2]) {
    const world = await several(t, { connected }), f = await page(t, 'pages-' + connected, world, '#/overview'), texts = {};
    for (const place of ['overview', 'desktops', 'users', 'monitoring', 'log/admin', 'updates', 'downloads', 'notices', 'proxmox', 'server-access', 'backup', 'server-info', 'licenses']) { await f.go(place); texts[place] = f.content.textContent; assert.ok(texts[place].length > 20, place); }
    // This server keeps its data in memory: it has nothing to back up.
    assert.deepEqual(f.refusals, [['GET', '/backup', 503, 'backup_unavailable']]); f.refusals.length = 0; await f.go('overview'); const nodes = [...f.content.querySelectorAll('.res-nodes td.col-node')].map(cell => cell.textContent);
    assert.deepEqual(nodes, connected === 1 ? ['pve'] : ['본사 · pve', '지점 · pve']); assert.equal(/본사|지점/.test(Object.values(texts).join('')), connected === 2);
    // One of them stops answering while the page is open.
    if (connected === 2) { await world.fakes[1].set('refused'); await f.go('proxmox'); await f.press(f.content, '새로고침'); assert.deepEqual(f.rows().map(row => row[1]), ['연결됨', '연결 오류']); assert.match(f.notice(), /지점/); }
  }
});
