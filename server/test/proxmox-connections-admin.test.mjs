// The life of a Proxmox connection in the administrator console when there are several (docs/design-multi-proxmox.md chapter 3,
// P1 to P28; chapter 14, tests 5 and 6). Against fake Proxmox servers with the same node name and the same VM IDs, over real
// TLS: one that is asked with the token of another fails the test.
import test from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { pasted, refused, several, until } from './fixtures/connections-admin.mjs';
import { adminServer } from './fixtures/proxmox-node.mjs';
import { connectAll, fakeProxmox, machineUuid } from './helpers/several-proxmox.mjs';
import { addConnection, connectionList, maxConnections, sealedConnection, syncKey } from '../src/proxmox-connections.mjs';
import { PowerControl } from '../src/power.mjs';
import { Vault } from '../src/vault.mjs';
import { auditPage } from '../src/audit-log.mjs';

const host = '127.0.0.1';
// What the power control says of a connection (power.mjs), and which ones it was told to forget.
function standIn(t) {
  const before = ['connectionBusy', 'forgetConnection', 'connectionError', 'dropLate'].map(key => [key, Object.getOwnPropertyDescriptor(PowerControl.prototype, key)]), said = { busy: new Set(), dead: new Map(), forgotten: [], dropped: [] };
  Object.defineProperties(PowerControl.prototype, { connectionBusy: { configurable: true, writable: true, value: n => said.busy.has(n) }, connectionError: { configurable: true, writable: true, value: n => said.dead.get(n) ?? null }, forgetConnection: { configurable: true, writable: true, value: n => { said.forgotten.push(n); } }, dropLate: { configurable: true, writable: true, value: id => { said.dropped.push(id); } } });
  t.after(() => { for (const [key, descriptor] of before) if (descriptor) Object.defineProperty(PowerControl.prototype, key, descriptor); else delete PowerControl.prototype[key]; });
  return said;
}
const revisionOf = async (world, n) => (await world.entry(n)).revision;

// --- adding ------------------------------------------------------------------
test('P1: the first connection is saved and told as ever, and nobody is asked for a name', async t => {
  const fake = await fakeProxmox(t, { vmids: [] }), { call, store } = await adminServer(t);
  const empty = (await call('/inventory')).body;
  assert.deepEqual([empty.proxmox.configured, empty.proxmox.state, empty.proxmoxConnections], [false, 'unconfigured', []]);
  assert.equal((await call('/proxmox', 'PUT', pasted(fake, { revision: null }))).status, 200);
  const checked = await call('/proxmox/sync', 'POST', {}); assert.equal(checked.status, 200); assert.equal(checked.body.onboarding.complete, true);
  const { proxmox, proxmoxConnections } = (await call('/inventory')).body, { setupScriptSha256, ...same } = proxmox;
  assert.match(setupScriptSha256, /^[0-9a-f]{64}$/);
  assert.deepEqual(proxmoxConnections, [{ connection: 1, name: null, off: false, desktopCount: 0, ...same }]);
  assert.equal(store.setting('proxmox_connections'), undefined, 'a released server reads the database as before'); assert.equal(store.db.prepare('PRAGMA user_version').get().user_version, 19);
  assert.equal(JSON.stringify(proxmoxConnections).includes(fake.secret), false);
});
test('the first connection can be added with the new request too, with a name or without', async t => {
  for (const name of [undefined, '본사']) {
    const fake = await fakeProxmox(t, { vmids: [100] }), { call } = await adminServer(t), answer = await call('/proxmox/connections', 'POST', pasted(fake, name ? { name } : {}));
    assert.equal(answer.status, 201, JSON.stringify(answer.body));
    const { connection, checked, errorCode, proxmoxConnections, proxmox, onboarding } = answer.body;
    assert.deepEqual([connection, checked, errorCode, proxmoxConnections.length, proxmoxConnections[0].name, proxmox.state, onboarding.complete], [1, true, null, 1, name ?? null, 'ok', true]);
    // What was read beside it is known at once.
    assert.deepEqual([proxmox.vmAccess, proxmox.powerPrivilege, proxmox.consolePrivilege], ['all', 'granted', 'granted']);
  }
});
test('P2: a second Proxmox: a new number, a newer database, and nothing of the first one changes', async t => {
  const world = await several(t, { connected: 1 }), { call, fakes, of, version, audited, store } = world, [first, second] = fakes;
  store.assign('alice', 'pve-100', 'fixture'); assert.equal((await call('/proxmox/sync', 'POST', {})).status, 200);
  const before = of(1); assert.equal(version(), 19); second.vms.get(100).name = '지점 VM';
  const answer = await call('/proxmox/connections', 'POST', pasted(second, { name: ' 지점 ', firstName: '본사' }));
  assert.equal(answer.status, 201, JSON.stringify(answer.body));
  assert.deepEqual([answer.body.connection, answer.body.checked, answer.body.errorCode, version()], [2, true, null, 20]);
  assert.equal(of(1), before, 'the sealed settings, the desktops, the assignments and the Hosts of the first one');
  assert.deepEqual((await world.list()).map(({ connection, name, off, desktopCount, state, endpoint }) => ({ connection, name, off, desktopCount, state, endpoint })),
    [{ connection: 1, name: '본사', off: false, desktopCount: 2, state: 'ok', endpoint: first.settings().endpoint }, { connection: 2, name: '지점', off: false, desktopCount: 0, state: 'ok', endpoint: second.settings().endpoint }]);
  assert.deepEqual(audited('proxmox_connection_*'), [`proxmox_connection_renamed 1:본사:${host}`, `proxmox_connection_added 2:지점:${host}`]);
  // A page from before goes on with the one it knew.
  assert.equal((await call('/inventory')).body.proxmox.endpoint, first.settings().endpoint);
  assert.ok(!JSON.stringify(answer.body).includes(second.secret));
});
test('P2: names nobody types: each Proxmox goes by its only node, and by its address where that says nothing', async t => {
  for (const [nodes, body, names] of [
    [[['pve-main'], ['pve-annex']], {}, ['pve-main', 'pve-annex']], [[['pve-main'], ['pve-annex']], { name: '지점' }, ['pve-main', '지점']],
    // Both called the same (a fresh Proxmox is often "pve"), a cluster, one that does not say, a name that is taken by then.
    [[['pve'], ['PVE']], {}, [null, null]], [[['a', 'b'], ['pve-annex']], {}, [null, 'pve-annex']], [[null, null], {}, [null, null]], [[['pve-main'], ['x']], { name: 'PVE-Main' }, [null, 'PVE-Main']],
    [[['n'.repeat(41)], ['pve-annex']], {}, [null, 'pve-annex']], [[['pve-main'], ['본사']], { firstName: '본사' }, ['본사', null]]]) {
    const world = await several(t, { connected: 1 }); world.fakes.forEach((fake, i) => { fake.nodes = nodes[i]; });
    const answer = await world.call('/proxmox/connections', 'POST', pasted(world.fakes[1], body)); assert.equal(answer.status, 201, JSON.stringify(answer.body));
    assert.deepEqual([1, 2].map(n => answer.body.proxmoxConnections.find(row => row.connection === n).name), names, JSON.stringify([nodes, body]));
    assert.equal(world.version(), 20);
  }
  // A name somebody gave stays, whatever the node is called; and the third one is asked for no more than the second.
  const world = await several(t, { count: 3, connected: 2 }); world.fakes.forEach((fake, i) => { fake.nodes = ['node-' + i]; }); const before = (await world.list()).map(row => row.name);
  const third = await world.call('/proxmox/connections', 'POST', pasted(world.fakes[2])); assert.equal(third.status, 201, JSON.stringify(third.body));
  assert.deepEqual((await world.list()).map(row => row.name).sort(), [...before, 'node-2'].sort());
});
test('P2: names that are typed are told apart', async t => {
  const { call, fakes, unchanged } = await several(t, { connected: 1 }), ask = extra => unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], extra)));
  const asked = fakes[1].requests.length;
  for (const extra of [{ name: '지점', firstName: '지점' }, { name: 'Main', firstName: 'MAIN' }]) assert.deepEqual(refused(await ask(extra)), [409, 'proxmox_name_taken'], JSON.stringify(extra));
  for (const extra of [{ name: '', firstName: '본사' }, { name: 'a\nb', firstName: '본사' }, { name: '지점', firstName: 5 }, { name: 'x'.repeat(41), firstName: '본사' }]) assert.deepEqual(refused(await ask(extra)), [400, 'invalid_proxmox_name'], JSON.stringify(extra));
  assert.deepEqual(refused(await ask({ name: '지점', firstName: '본사', secret: '' })), [400, 'proxmox_secret_required'], 'its token is never taken from another connection');
  assert.deepEqual(refused(await ask({ name: '지점', firstName: '본사', revision: 'x' })), [400, 'unexpected_field']);
  assert.equal(fakes[1].requests.length, asked, 'its Proxmox was not asked for any of these');
  // Once the first has a name it stays, whatever an older look at the page sends.
  assert.equal((await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }))).status, 201);
});
test('P3: a new Proxmox can be added while the first one is down, unreadable or both', async t => {
  for (const broken of ['refused', 'unreadable']) {
    const world = await several(t, { connected: 1 }), { call, fakes, store } = world;
    if (broken === 'refused') await fakes[0].set('refused'); else store.keepSetting('proxmox', new Vault(randomBytes(32)).seal(fakes[0].settings()));
    const answer = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }));
    assert.deepEqual([answer.status, answer.body.checked], [201, true], broken);
    const [one, two] = await world.list(); assert.equal(two.state, 'ok'); assert.equal(one.name, '본사');
    if (broken === 'unreadable') assert.deepEqual([one.state, one.errorCode], ['error', 'proxmox_settings_unreadable']);
  }
});
test('P4: the address of a connection is not added again, and not given to another one', async t => {
  const world = await several(t, { count: 3 }), { call, fakes, unchanged, of } = world, before = [1, 2, 3].map(of);
  const again = await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '새 것' })));
  assert.deepEqual([...refused(again), again.body.error.details], [409, 'proxmox_already_connected', { connection: 2, name: '지점' }]);
  // Written another way it is the same address.
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '새 것', endpoint: fakes[1].settings().endpoint + '/' })))), [409, 'proxmox_already_connected']);
  const moved = await unchanged(async () => call('/proxmox/connections/1', 'PUT', pasted(fakes[2], { revision: await revisionOf(world, 1) })));
  assert.deepEqual([...refused(moved), moved.body.error.details], [409, 'proxmox_already_connected', { connection: 3, name: '연구소' }]);
  // One that is not used is still that address.
  assert.equal((await call('/proxmox/connections/2', 'PUT', { off: true })).status, 200);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '새 것' })))), [409, 'proxmox_already_connected']);
  assert.deepEqual([1, 2, 3].map(of), before);
});
test('P5, P6: the same Proxmox under another port or node is asked about before it is saved', async t => {
  const world = await several(t, { connected: 1 }), { call, fakes, unchanged, numbers } = world, [first, second] = fakes;
  // The second address shows the VMs of the first: one cluster, or one Proxmox behind two names.
  for (const [vmid, vm] of first.vms) second.vms.set(vmid, { ...vm }); second.vms.set(900, { ...second.vms.get(100), uuid: machineUuid(9, 900) });
  first.vms.set(700, { ...first.vms.get(100), uuid: machineUuid(1, 700) }); second.vms.set(700, { ...first.vms.get(700) }); // not registered here: only their own lists say it
  const add = extra => call('/proxmox/connections', 'POST', pasted(second, { name: '지점', firstName: '본사', ...extra })), question = await unchanged(() => add());
  assert.deepEqual(refused(question), [409, 'proxmox_same_machines']);
  const { confirm, ...details } = question.body.error.details; assert.match(confirm, /^[0-9a-f]{32}$/);
  assert.deepEqual(details, { connection: 1, name: null, same: 3, of: 3, sameCa: false });
  assert.deepEqual(refused(await unchanged(() => add({ confirmSame: '0'.repeat(32) }))), [409, 'proxmox_same_machines']);
  assert.deepEqual(refused(await unchanged(() => add({ confirmSame: 'yes' }))), [400, 'invalid_proxmox_confirmation']);
  // What nobody had seen before the first one answered: with it away, its registered VMs still say it.
  await first.set('refused'); const away = await unchanged(() => add()); assert.deepEqual([away.body.error.details.same, away.body.error.details.of], [2, 2]);
  assert.equal((await add({ confirmSame: confirm })).status, 201, 'the administrator has the last word'); assert.deepEqual(numbers(), [1, 2]);
});
test('P5: other machines under the same node names and VM IDs are another Proxmox, and nothing is asked', async t => {
  const { call, fakes } = await several(t, { connected: 1 });
  const answer = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' })); assert.equal(answer.status, 201, JSON.stringify(answer.body));
});
test('P5: a Proxmox that is known to be away, or not used, is not waited for', async t => {
  const said = standIn(t), { call, fakes, numbers } = await several(t, { count: 4, connected: 3 }); await fakes[0].set('silent'); said.dead.set(1, 'proxmox_unreachable');
  assert.equal((await call('/proxmox/connections/2', 'PUT', { off: true })).status, 200); for (const fake of fakes) fake.forget();
  const began = performance.now(), answer = await call('/proxmox/connections', 'POST', pasted(fakes[3], { name: '새 것' }));
  assert.equal(answer.status, 201, JSON.stringify(answer.body)); assert.ok(performance.now() - began < 3000, 'not the 8 s of a request without an answer');
  assert.deepEqual([fakes[0].requests.length, fakes[1].requests.length], [0, 0]); assert.ok(fakes[2].asked('cluster/resources').length); assert.deepEqual(numbers(), [1, 2, 3, 4]);
});
for (const [mode, code] of [['refused', 'proxmox_unreachable'], ['denied', 'proxmox_permission_denied'], ['certificate', 'proxmox_certificate_error'], ['broken', 'proxmox_request_failed']]) test(`P7: a Proxmox that cannot be checked is kept with its token (${mode})`, async t => {
  const world = await several(t, { connected: 1 }), { call, fakes, store, vault, of } = world, before = of(1);
  await fakes[1].set(mode);
  const answer = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }));
  assert.deepEqual([answer.status, answer.body.connection, answer.body.checked, answer.body.errorCode], [201, 2, false, code]);
  const entry = await world.entry(2); assert.deepEqual([entry.state, entry.errorCode, entry.checkedAt, entry.name], ['error', code, null, '지점']); assert.ok(entry.attemptedAt);
  assert.equal(vault.open(store.setting('proxmox:2')).secret, fakes[1].secret); assert.equal(of(1), before);
  await fakes[1].set('ok'); const again = await call('/proxmox/connections/2/sync', 'POST', {});
  assert.equal(again.status, 200, JSON.stringify(again.body)); assert.equal((await world.entry(2)).state, 'ok');
});
test('P8: a token that may not see any VM is kept and told, not called connected', async t => {
  const world = await several(t, { connected: 1 }), { call, fakes } = world; fakes[1].rights = { 'Sys.Audit': 1 };
  const answer = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }));
  assert.deepEqual([answer.status, answer.body.checked, answer.body.errorCode], [201, false, 'proxmox_audit_missing']);
  assert.deepEqual([(await world.entry(2)).state, (await world.entry(2)).vmAccess], ['error', 'none']);
  assert.deepEqual(refused(await call('/proxmox/connections/2/sync', 'POST', {})), [502, 'proxmox_audit_missing'], 'with nothing registered there, as with one connection');
  assert.equal((await world.entry(1)).state === 'error', false);
});
test('P9: a token that sees some VMs only says so, for its own connection', async t => {
  const world = await several(t, { connected: 1 }), { call, fakes } = world;
  fakes[1].answer = (seen, _req, res) => { if (seen.what !== 'access/permissions') return false; const path = seen.query.get('path'); res.writeHead(200); res.end(JSON.stringify({ data: path ? { [path]: {} } : { '/vms/100': { 'VM.Audit': 1, 'VM.PowerMgmt': 1 } } })); return true; };
  const answer = await call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }));
  assert.deepEqual([answer.status, answer.body.checked], [201, true]); assert.equal((await world.entry(2)).vmAccess, 'some');
  await call('/proxmox/connections/1/sync', 'POST', {}); assert.equal((await world.entry(1)).vmAccess, 'all');
});
test('P10, P11: a token of another realm is taken, an address with a path is not', async t => {
  const fake = await fakeProxmox(t, { vmids: [] }), { call } = await adminServer(t); fake.allowStrangers = true;
  assert.deepEqual(refused(await call('/proxmox/connections', 'POST', pasted(fake, { endpoint: fake.settings().endpoint + '/pve' }))), [400, 'invalid_proxmox_endpoint']);
  const answer = await call('/proxmox/connections', 'POST', pasted(fake, { tokenId: 'root@pam!mine' }));
  assert.deepEqual([answer.status, answer.body.errorCode, answer.body.proxmox.userId, answer.body.proxmox.tokenName], [201, 'proxmox_permission_denied', 'root@pam', 'mine']);
});
test('P12: two administrators add at once: both are kept, and the same address only once', async t => {
  const world = await several(t, { count: 3, connected: 1 }), { call, fakes, numbers, version } = world;
  // Both are past the first look when the other one saves.
  let waiting = 0, release; const gate = new Promise(resolve => { release = resolve; }), hold = async seen => { if (seen.what === 'cluster/resources') { waiting++; await gate; } return false; };
  fakes[1].answer = hold; fakes[2].answer = hold;
  const add = (fake, name) => call('/proxmox/connections', 'POST', pasted(fake, { name, firstName: '본사' })), both = [add(fakes[1], '지점'), add(fakes[2], '연구소'), add(fakes[1], '지점 2')];
  await until(() => waiting >= 3); release();
  const answers = await Promise.all(both); assert.equal(answers.filter(({ status }) => status === 201).length, 2);
  const late = answers.find(({ status }) => status !== 201); assert.deepEqual(refused(late), [409, 'proxmox_already_connected']); assert.match(late.body.error.details.name, /^지점/);
  assert.deepEqual(numbers(), [1, 2, 3]); assert.equal(version(), 20); assert.equal(connectionList(world.store)[0].name, '본사');
});
test('P13: this server\'s own address, and one too many', async t => {
  const world = await several(t, { connected: 1 }), { call, fakes, store, vault, unchanged } = world;
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사', endpoint: 'https://connection-tests.example' })))), [400, 'invalid_proxmox_endpoint']);
  assert.deepEqual(refused(await unchanged(async () => call('/proxmox', 'PUT', pasted(fakes[1], { endpoint: 'https://connection-tests.example:443', revision: await revisionOf(world, 1) })))), [400, 'invalid_proxmox_endpoint']);
  store.transaction(() => { for (let n = 2; n <= maxConnections; n++) addConnection(store, { name: 'n' + n, sealed: vault.seal({ ...fakes[1].settings(), endpoint: `https://pve-${n}.test:8006` }) }); });
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '하나 더', firstName: '본사' })))), [409, 'proxmox_connections_full']);
});
test('an add that stops in the middle leaves no connection, no name and no newer database', async t => {
  const { call, fakes, store, unchanged, numbers } = await several(t, { connected: 1 });
  for (const key of ['proxmox:2', 'proxmox_sync:2', 'proxmox_token_status:2', 'proxmox_connections']) {
    store.db.exec(`CREATE TEMP TRIGGER stop_here BEFORE INSERT ON settings WHEN NEW.key='${key}' BEGIN SELECT RAISE(ABORT,'stopped here'); END`);
    const answer = await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' })), key);
    store.db.exec('DROP TRIGGER stop_here'); assert.equal(answer.status, 500, key);
  }
  assert.deepEqual(numbers(), [1]);
});
test('an administrator who is no longer one while the new Proxmox is read adds nothing', async t => {
  const { call, fakes, store, unchanged } = await several(t, { connected: 1 });
  fakes[1].answer = seen => { if (seen.what === 'cluster/resources') store.db.prepare('DELETE FROM sessions').run(); return false; };
  const answer = await unchanged(() => call('/proxmox/connections', 'POST', pasted(fakes[1], { name: '지점', firstName: '본사' }))); assert.equal(answer.status, 401);
});

// --- changing ----------------------------------------------------------------
test('P14: a name alone changes nothing else, not even what was read', async t => {
  const said = standIn(t), world = await several(t), { call, of, audited, unchanged } = world, before = [of(1), of(2)];
  const answer = await call('/proxmox/connections/2', 'PUT', { name: '부산 지점' });
  assert.deepEqual([answer.status, answer.body.proxmoxConnections.map(row => row.name)], [200, ['본사', '부산 지점']]); assert.deepEqual([of(1), of(2)], before);
  assert.deepEqual(audited('proxmox_connection_renamed').at(-1), `proxmox_connection_renamed 2:부산 지점:${host}`); assert.deepEqual(said.forgotten, []);
  await unchanged(() => call('/proxmox/connections/2', 'PUT', { name: '부산 지점' }), 'the same name again');
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', { name: '본사' }))), [409, 'proxmox_name_taken']);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', { name: '지점', off: true }))), [400, 'unexpected_field']);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/7', 'PUT', { name: '없음' }))), [404, 'proxmox_connection_not_found']);
  // One connection can have a name too: nothing else becomes different.
  const alone = await several(t, { count: 1 }); assert.equal((await alone.call('/proxmox/connections/1', 'PUT', { name: '집' })).status, 200); assert.equal(alone.version(), 19);
});
test('P15: a new token for one connection: only that one begins anew, and the same content writes nothing', async t => {
  const said = standIn(t), world = await several(t), { call, fakes, store, vault, of, audited, unchanged } = world;
  for (const n of [1, 2]) assert.equal((await call(`/proxmox/connections/${n}/sync`, 'POST', {})).status, 200);
  const before = of(1), revision = await revisionOf(world, 2);
  await unchanged(() => call('/proxmox/connections/2', 'PUT', pasted(fakes[1], { revision })), 'the same settings'); assert.deepEqual(said.forgotten, []);
  fakes[1].allowStrangers = true;
  const answer = await call('/proxmox/connections/2', 'PUT', pasted(fakes[1], { secret: 'another-fixture-only-secret', revision }));
  assert.equal(answer.status, 200, JSON.stringify(answer.body)); assert.deepEqual(said.forgotten, [2]); assert.equal(of(1), before);
  assert.equal(vault.open(store.setting('proxmox:2')).secret, 'another-fixture-only-secret'); assert.equal((await world.entry(2)).state, 'unchecked'); assert.equal((await world.entry(1)).state, 'ok');
  assert.equal(audited('proxmox_connection_*').at(-1), `proxmox_connection_changed 2:지점:${host}`);
  // What another administrator saved meanwhile is not overwritten, and a save says what it has seen.
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', pasted(fakes[1], { revision })))), [409, 'proxmox_connection_changed']);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', pasted(fakes[1])))), [400, 'invalid_proxmox_revision']);
});
test('P15: the token of a connection is never taken for another one', async t => {
  const world = await several(t), { call, fakes, unchanged } = world, { secret: _secret, ...known } = pasted(fakes[1]), revision = await revisionOf(world, 2);
  // Without a secret its own one goes on being used for its own address ...
  assert.equal((await call('/proxmox/connections/2', 'PUT', { ...known, expiresAt: '2030-01-01T00:00:00Z', revision })).status, 200);
  // ... and that of connection 1 does not help, whatever else of it is named.
  const { secret: _other, ...first } = pasted(fakes[0]), answer = await unchanged(async () => call('/proxmox/connections/2', 'PUT', { ...first, endpoint: 'https://elsewhere.test:8006', revision: await revisionOf(world, 2) }));
  assert.deepEqual(refused(answer), [400, 'proxmox_secret_required']);
});
test('P16: how long a token lasts is asked and kept for its own connection', async t => {
  const world = await several(t), { call, fakes, store, audited } = world, at = Math.floor(Date.now() / 1000) + 30 * 86400;
  fakes[1].answer = (seen, _req, res) => { if (!/^access\/users\/[^/]+\/token/.test(seen.what)) return false; res.writeHead(200); res.end(JSON.stringify({ data: { expire: at } })); return true; };
  const first = store.setting('proxmox_token_status'), answer = await call('/proxmox/connections/2/status');
  assert.equal(answer.status, 200); assert.equal((await world.entry(2)).expiresAt, new Date(at * 1000).toISOString()); assert.equal((await world.entry(1)).expiresAt, null);
  assert.equal(store.setting('proxmox_token_status'), first); assert.equal(fakes[0].requests.length, 0);
  assert.deepEqual(audited('integration_updated'), ['integration_updated proxmox_token_status:2']);
  // Bookkeeping, like the same row of the first connection.
  store.audit('integration_updated', 'a', 'proxmox_sync:3'); store.audit('integration_updated', 'a', 'proxmox_sync:x');
  const rows = routine => auditPage(store, { from: 0, to: Date.now() + 1000, routine }).audit.filter(row => row.event === 'integration_updated').map(row => row.subject);
  assert.deepEqual(rows(false), ['proxmox_sync:x']); assert.equal(rows(true).length, 3);
});
test('P17, P19: another address for one connection: its desktops are found there, and those of the others stay', async t => {
  const world = await several(t, { vmids: [100, 101, 102] }), { call, store, of, places, connected, unchanged } = world, moved = await fakeProxmox(t, { k: 2, vmids: [100, 101, 102] });
  moved.node = 'pve-new'; for (const vm of moved.vms.values()) vm.node = 'pve-new'; // the same token and the same VMs, on a node with another name
  const before = of(1), vm = moved.vms.get(102); moved.vms.delete(102); moved.vms.set(350, vm);
  const change = async extra => call('/proxmox/connections/2', 'PUT', pasted(moved, { revision: await revisionOf(world, 2), ...extra }));
  // A copy that is off while the Host is connected is not the VM.
  const id = store.db.prepare('SELECT id FROM desktops WHERE pve_conn=2 AND pve_vmid=101').get().id; connected.add(id); moved.vms.get(101).status = 'stopped';
  const copy = await unchanged(() => change()); assert.deepEqual([...refused(copy), copy.body.error.details.missing.map(({ id: who, reason }) => [who, reason])], [409, 'proxmox_address_some_missing', [[id, 'off']]]);
  moved.vms.get(101).status = 'running';
  const answer = await change(); assert.deepEqual([answer.status, answer.body.found, answer.body.total], [200, 3, 3], JSON.stringify(answer.body));
  assert.equal(of(1), before); assert.deepEqual(store.db.prepare('SELECT pve_node,pve_vmid FROM desktops WHERE pve_conn=2 ORDER BY pve_vmid').all().map(row => `${row.pve_node}:${row.pve_vmid}`), ['pve-new:100', 'pve-new:101', 'pve-new:350']);
  assert.deepEqual([places()['pve-100'], places()['pve-102']], ['pve:100', 'pve:102']);
  await world.fakes[1].set('ok'); for (const fake of world.fakes) fake.forget(); assert.equal((await call('/proxmox/connections/2/sync', 'POST', {})).body.unavailable, 0);
  assert.deepEqual([world.fakes[0].requests.length, world.fakes[1].requests.length], [0, 0], 'neither the other connection nor the old address is asked');
});
test('P17: none or only some of its desktops at the new address, and an address that was changed meanwhile', async t => {
  const world = await several(t), { call, unchanged, store } = world, moved = await fakeProxmox(t, { k: 2, vmids: [100] }), change = async extra => call('/proxmox/connections/2', 'PUT', pasted(moved, { revision: await revisionOf(world, 2), ...extra }));
  const some = await unchanged(() => change()); assert.deepEqual([...refused(some), some.body.error.details.found, some.body.error.details.total], [409, 'proxmox_address_some_missing', 1, 2]);
  const confirmMissing = some.body.error.details.confirm; moved.vms.clear();
  assert.deepEqual(refused(await unchanged(() => change({ confirmMissing }))), [409, 'proxmox_address_no_desktops']);
  // Another administrator gives the same address to a new connection while the desktops are looked for.
  const clean = await fakeProxmox(t, { k: 2, vmids: [100, 101] });
  clean.answer = seen => { if (seen.what === 'config' && !world.numbers().includes(3)) store.transaction(() => addConnection(store, { name: '새 것', sealed: world.vault.seal(clean.settings()) })); return false; };
  const late = await call('/proxmox/connections/2', 'PUT', pasted(clean, { revision: await revisionOf(world, 2) }));
  assert.deepEqual([...refused(late), late.body.error.details.connection], [409, 'proxmox_already_connected', 3]); assert.equal((await world.entry(2)).endpoint, world.fakes[1].settings().endpoint);
});
test('P21: settings that cannot be opened: the page stays, and new ones can be saved', async t => {
  const world = await several(t), { call, fakes, store, unchanged, of } = world, good = of(1);
  store.keepSetting('proxmox:2', new Vault(randomBytes(32)).seal(fakes[1].settings()));
  const { body } = await call('/inventory'), entry = body.proxmoxConnections.find(row => row.connection === 2);
  assert.equal(body.proxmox.endpoint, fakes[0].settings().endpoint); assert.deepEqual([entry.name, entry.configured, entry.state, entry.errorCode, entry.desktopCount, entry.off], ['지점', true, 'error', 'proxmox_settings_unreadable', 2, false]);
  assert.match(entry.revision, /^[0-9a-f]{32}$/); for (const key of ['endpoint', 'tokenId', 'ca', 'expiresAt', 'checkedAt', 'vmCount']) assert.equal(entry[key], null, key);
  assert.deepEqual(Object.keys(entry).sort(), Object.keys(body.proxmoxConnections.find(row => row.connection === 1)).sort(), 'the same fields as any other');
  assert.deepEqual((await call('/resources')).body.proxmoxConditions.map(row => [row.connection, row.errorCode]), [[1, null], [2, 'proxmox_settings_unreadable']]);
  for (const [path, method, data] of [['sync', 'POST', {}], ['status'], ['vms'], ['console-permission', 'POST', {}]]) assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2/' + path, method, data))), [503, 'proxmox_settings_unreadable'], path);
  const { secret: _secret, ...known } = pasted(fakes[1]);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', { ...known, revision: entry.revision }))), [400, 'proxmox_secret_required']);
  const saved = await call('/proxmox/connections/2', 'PUT', pasted(fakes[1], { revision: entry.revision })); assert.deepEqual([saved.status, saved.body.found], [200, 2], 'its desktops are looked for: nobody knows the old address');
  assert.equal(of(1), good); assert.equal((await world.entry(2)).state, 'ok');
  // The first one as well: a page from before gets an answer.
  store.keepSetting('proxmox', new Vault(randomBytes(32)).seal(fakes[0].settings())); const old = (await call('/inventory')).body.proxmox; assert.deepEqual([old.configured, old.state, old.errorCode], [true, 'error', 'proxmox_settings_unreadable']);
});

// --- checks ------------------------------------------------------------------
test('a check is about its own connection: it neither ends nor waits for that of another one', async t => {
  const world = await several(t), { call, fakes, of } = world; let release; const gate = new Promise(resolve => { release = resolve; });
  fakes[0].answer = async () => { await gate; return false; };
  const held = call('/proxmox/connections/1/sync', 'POST', {}); await until(() => fakes[0].requests.length);
  const before = of(1), second = await call('/proxmox/connections/2/sync', 'POST', {});
  assert.deepEqual([second.status, second.body.count, second.body.unavailable], [200, 2, 0]); assert.equal(of(1), before, 'the first one is still being read');
  release(); const first = await held; assert.deepEqual([first.status, first.body.count, first.body.unavailable], [200, 2, 0], JSON.stringify(first.body));
});
test('a later check of the same connection takes over, and a save of another one does not disturb it', async t => {
  const world = await several(t), { call, fakes } = world; let release; const gate = new Promise(resolve => { release = resolve; }); let hold = true;
  fakes[0].answer = async () => { if (hold) await gate; return false; };
  const held = call('/proxmox/connections/1/sync', 'POST', {}); await until(() => fakes[0].requests.length); hold = false;
  fakes[1].allowStrangers = true; assert.equal((await call('/proxmox/connections/2', 'PUT', pasted(fakes[1], { secret: 'another-fixture-only-secret', revision: await revisionOf(world, 2) }))).status, 200);
  assert.equal((await call('/proxmox/connections/1/sync', 'POST', {})).status, 200); release(); assert.deepEqual(refused(await held), [409, 'proxmox_sync_superseded']);
});
test('each check and each state is told with its own connection, and old requests mean the lowest number in use', async t => {
  const world = await several(t, { count: 3 }), { call, fakes, store } = world; await fakes[1].set('denied');
  for (const n of [1, 2, 3]) assert.equal((await call(`/proxmox/connections/${n}/sync`, 'POST', {})).status, 200, String(n));
  assert.deepEqual((await world.list()).map(row => [row.name, row.connection, row.state, row.errorCode, row.unavailableCount]), [['본사', 1, 'ok', null, 0], ['연구소', 3, 'ok', null, 0], ['지점', 2, 'error', 'proxmox_permission_denied', 2]], 'by name');
  assert.deepEqual(store.db.prepare("SELECT subject FROM audit_events WHERE event='registered_hosts_refreshed' ORDER BY id").all().map(row => row.subject), ['2:0', 'n2:2:2:proxmox_permission_denied', 'n3:2:0']);
  for (const fake of fakes) fake.forget();
  const vms = await call('/proxmox/connections/3/vms'); assert.deepEqual([vms.status, vms.body.vms.map(vm => vm.machineUuid)], [200, [machineUuid(3, 100), machineUuid(3, 101)]]); assert.equal(vms.body.proxmoxConnections.length, 3);
  assert.equal((await call('/proxmox/vms')).body.vms[0].machineUuid, machineUuid(1, 100)); assert.equal(fakes[1].requests.length, 0);
  // The first one put aside: the next one is what such a page reads.
  assert.equal((await call('/proxmox/connections/1', 'PUT', { off: true })).status, 200); assert.equal((await call('/proxmox/status')).status, 200);
  await fakes[1].set('ok'); fakes[0].forget(); assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.endpoint, fakes[1].settings().endpoint); assert.equal(fakes[0].requests.length, 0);
});
test('the permission for the Console is asked and remembered for each connection', async t => {
  const world = await several(t), { call, fakes } = world; fakes[1].rights = { 'VM.Audit': 1, 'VM.PowerMgmt': 1 };
  for (const [n, granted] of [[1, true], [2, false]]) assert.equal((await call(`/proxmox/connections/${n}/console-permission`, 'POST', {})).body.granted, granted);
  assert.deepEqual([(await world.entry(1)).consolePrivilege, (await world.entry(2)).consolePrivilege], ['granted', 'missing']);
  assert.equal((await call('/proxmox/console-permission', 'POST', {})).body.granted, true);
});
test('a save without a number is taken only while it can mean one connection', async t => {
  const { call, fakes, unchanged } = await several(t);
  assert.deepEqual(refused(await unchanged(() => call('/proxmox', 'PUT', pasted(fakes[0], { secret: 'older-page-only-secret' })))), [409, 'proxmox_connection_required']);
  const alone = await several(t, { count: 1 }); alone.fakes[0].allowStrangers = true; assert.equal((await alone.call('/proxmox', 'PUT', pasted(alone.fakes[0], { secret: 'older-page-only-secret' }))).status, 200);
});
test('a Proxmox task is asked about where its desktop is', async t => {
  const world = await several(t), { call, fakes, store, ids } = world, upid = 'UPID:pve:00000001:00000002:00000003:qmstart:100:fixture@pve!t:', stray = 'UPID:pve:00000009:00000002:00000003:qmstart:100:fixture@pve!t:';
  store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,active,submitted_at,guard_until,config_stamp,pve_node,pve_task) VALUES('t1',?,(SELECT id FROM users LIMIT 1),'start','stopped',0,1,1,'x','pve',?)").run(ids(2, 100), upid);
  for (const fake of fakes) fake.tasks.set(upid, { status: 'stopped', exitstatus: fake.k === 2 ? 'OK' : 'wrong one' });
  assert.deepEqual((await call('/proxmox/task', 'POST', { node: 'pve', task: upid })).body, { status: 'stopped', exitStatus: 'OK' }); assert.equal(fakes[0].requests.length, 0);
  assert.deepEqual(refused(await call('/proxmox/task', 'POST', { node: 'pve', task: stray })), [409, 'proxmox_connection_required']); assert.deepEqual(refused(await call('/proxmox/task', 'POST', { node: 7, task: stray })), [400, 'invalid_task']);
  assert.equal((await call('/proxmox/connections/1', 'PUT', { off: true })).status, 200); fakes[1].tasks.set(stray, { status: 'running' });
  assert.deepEqual((await call('/proxmox/task', 'POST', { node: 'pve', task: stray })).body, { status: 'running', exitStatus: null });
});

// --- not used, removed --------------------------------------------------------
test('P25-1: a connection that is put aside is kept, not read, and everything of it is there when it comes back', async t => {
  const said = standIn(t), world = await several(t), { call, fakes, of, audited, unchanged, server } = world, before = [of(1), of(2)];
  said.busy.add(2); assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', { off: true }))), [409, 'proxmox_connection_busy']); said.busy.clear();
  assert.deepEqual(refused(await unchanged(() => call('/proxmox/connections/2', 'PUT', { off: 1 }))), [400, 'invalid_proxmox_off']);
  const off = await call('/proxmox/connections/2', 'PUT', { off: true }); assert.deepEqual([off.status, off.body.proxmoxConnections.map(row => [row.connection, row.off])], [200, [[1, false], [2, true]]]);
  assert.deepEqual([of(1), of(2)], before); assert.deepEqual(said.forgotten, [2]); await unchanged(() => call('/proxmox/connections/2', 'PUT', { off: true })); assert.deepEqual(said.forgotten, [2]);
  fakes[1].forget();
  for (const [path, method, data] of [['sync', 'POST', {}], ['status'], ['vms'], ['console-permission', 'POST', {}]]) assert.deepEqual(refused(await call('/proxmox/connections/2/' + path, method, data)), [409, 'proxmox_not_configured'], path);
  assert.equal(fakes[1].requests.length, 0);
  // It can still be given a name and another token, and the last one in use can be put aside too.
  assert.equal((await call('/proxmox/connections/2', 'PUT', { name: '연구용' })).status, 200);
  const entry = await world.entry(2); assert.deepEqual([entry.name, entry.off, entry.endpoint], ['연구용', true, fakes[1].settings().endpoint]);
  assert.equal((await call('/proxmox/connections/1', 'PUT', { off: true })).status, 200);
  const both = (await call('/inventory')).body; assert.deepEqual([both.proxmox.configured, both.proxmoxConnections.length, both.onboarding.complete], [false, 2, true]); assert.equal((await call('/resources')).status, 200);
  for (const n of [1, 2]) assert.equal((await call('/proxmox/connections/' + n, 'PUT', { off: false })).status, 200); assert.equal((await call('/proxmox/connections/2/sync', 'POST', {})).status, 200);
  assert.deepEqual(audited('proxmox_connection_o*'), ['proxmox_connection_off 2:지점:127.0.0.1', 'proxmox_connection_off 1:본사:127.0.0.1', 'proxmox_connection_on 1:본사:127.0.0.1', 'proxmox_connection_on 2:연구용:127.0.0.1']);
  assert.ok(server);
});
test('a check that is under way when its connection is put aside keeps nothing', async t => {
  const world = await several(t), { call, fakes, of } = world; let release; const gate = new Promise(resolve => { release = resolve; });
  fakes[1].answer = async () => { await gate; return false; };
  const held = call('/proxmox/connections/2/sync', 'POST', {}); await until(() => fakes[1].requests.length);
  assert.equal((await call('/proxmox/connections/2', 'PUT', { off: true })).status, 200); const before = of(2); release();
  assert.deepEqual(refused(await held), [409, 'proxmox_settings_changed']); assert.equal(of(2), before);
});
test('P22, P24, P28: a connection without desktops goes with its rows, and neither its number nor their ids come back', async t => {
  const said = standIn(t), world = await several(t, { hosts: false }), { call, fakes, store, of, audited, numbers, version } = world, rest = of(2);
  store.db.prepare("UPDATE desktops SET pve_vmid=NULL,pve_available=0 WHERE id='pve-101'").run(); // one that let go of its number (placeRegisteredVms)
  store.db.prepare("INSERT INTO settings(key,value) VALUES('vm_late_start','{\"pve-100\":{\"at\":1}}')").run();
  for (const fake of fakes) fake.forget(); await fakes[0].set('refused');
  const answer = await call('/proxmox/connections/1', 'DELETE', { revision: await revisionOf(world, 1) });
  assert.equal(answer.status, 200, JSON.stringify(answer.body)); assert.deepEqual(answer.body.proxmoxConnections.map(row => row.connection), [2]); assert.equal(answer.body.proxmox.endpoint, fakes[1].settings().endpoint);
  assert.equal(of(2), rest); assert.equal(store.db.prepare('SELECT count(*) n FROM desktops WHERE pve_conn=1').get().n, 0); assert.deepEqual(['proxmox', 'proxmox_sync', 'proxmox_token_status'].map(key => store.setting(key)), [undefined, undefined, undefined]);
  assert.equal(store.setting('vm_late_start'), '{}'); assert.deepEqual(JSON.parse(store.setting('retired_desktop_ids')), ['pve-100', 'pve-101']); assert.equal(version(), 20); assert.deepEqual([said.forgotten, said.dropped], [[1], ['pve-100', 'pve-101']]);
  assert.deepEqual(audited('*connection_removed'), ['proxmox_connection_removed 1:본사:127.0.0.1']); assert.deepEqual(audited('desktop_deleted'), []); assert.equal(fakes[0].requests.length + fakes[1].requests.length, 0, 'no Proxmox is asked');
  assert.deepEqual(refused(await call('/proxmox', 'PUT', pasted(fakes[0]))), [409, 'proxmox_connection_required'], 'an old page cannot mean the other one');
  await fakes[0].set('ok'); const again = await call('/proxmox/connections', 'POST', pasted(fakes[0], { name: '본사' })); assert.deepEqual([again.status, again.body.connection], [201, 3], JSON.stringify(again.body));
  assert.deepEqual(numbers(), [2, 3]);
});
test('P23, P25, P26: what keeps a connection from being removed', async t => {
  const said = standIn(t), world = await several(t), { call, store, ids, unchanged } = world, remove = async (n, revision) => call('/proxmox/connections/' + n, 'DELETE', { revision: revision ?? await revisionOf(world, n) });
  const used = await unchanged(() => remove(2)); assert.deepEqual([...refused(used), used.body.error.details], [409, 'proxmox_connection_in_use', { desktops: [{ id: ids(2, 100), name: 'VM 100 of 2' }, { id: ids(2, 101), name: 'VM 101 of 2' }] }]);
  // A registered desktop that is blocked (another machine has its number) is one all the same.
  store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(ids(2, 100)); store.db.prepare('UPDATE desktops SET pve_available=0 WHERE id=?').run(ids(2, 101));
  assert.deepEqual((await unchanged(() => remove(2))).body.error.details, { desktops: [{ id: ids(2, 101), name: 'VM 101 of 2' }] });
  store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(ids(2, 101));
  said.busy.add(2); assert.deepEqual(refused(await unchanged(() => remove(2))), [409, 'proxmox_connection_busy']); said.busy.clear();
  const seen = await revisionOf(world, 2);
  assert.deepEqual(refused(await unchanged(() => remove(2, '0'.repeat(32)))), [409, 'proxmox_connection_changed']); assert.deepEqual(refused(await unchanged(() => remove(2, 7))), [400, 'invalid_proxmox_revision']); assert.deepEqual(refused(await unchanged(() => remove(5, seen))), [404, 'proxmox_connection_not_found']);
  assert.equal((await remove(2, seen)).status, 200);
  store.db.prepare('DELETE FROM hosts').run(); assert.deepEqual(refused(await unchanged(() => remove(1))), [409, 'proxmox_last_connection']);
});
test('P26 with the real power control: a shutdown under way and an open Console hold their own connection, and only until they end', async t => {
  const world = await several(t, { vmids: [100] }), { call, fakes, store, ids, unchanged, server } = world, id = ids(2, 100), busy = [409, 'proxmox_connection_busy'];
  fakes[1].keepTasks = true;
  const sent = await call(`/desktops/${id}/power`, 'POST', { action: 'shutdown' }); assert.equal(sent.status, 202, JSON.stringify(sent.body));
  assert.equal(fakes[1].asked('status/shutdown', 100).length, 1); assert.equal(fakes[0].asked('status/shutdown').length, 0);
  const off = (n, value = true) => call('/proxmox/connections/' + n, 'PUT', { off: value });
  assert.deepEqual(refused(await off(2)), busy); assert.ok(sealedConnection(store, 2)); assert.equal((await world.entry(2)).off, false);
  assert.equal((await off(1)).status, 200, 'the other one is free'); assert.equal((await off(1, false)).status, 200);
  // A new name cuts nothing off. Neither does the end of the desktop's registration end the task.
  assert.equal((await call('/proxmox/connections/2', 'PUT', { name: '둘째' })).status, 200);
  store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(id); const remove = async () => call('/proxmox/connections/2', 'DELETE', { revision: await revisionOf(world, 2) });
  assert.deepEqual(refused(await remove()), busy); assert.equal(store.db.prepare('SELECT active FROM power_tasks WHERE desktop_id=?').get(id).active, 1);
  const task = [...fakes[1].tasks.keys()].at(-1); fakes[1].vms.get(100).status = 'stopped'; fakes[1].tasks.set(task, { status: 'stopped', exitstatus: 'OK' });
  await until(() => store.db.prepare('SELECT active FROM power_tasks WHERE desktop_id=?').get(id).active === 0);
  const { grants } = server.relay.console; grants.set('fixture', { id: 'fixture', conn: 2, desktopId: id, userId: 'nobody', expiresAt: Infinity });
  assert.deepEqual(refused(await unchanged(remove)), busy); assert.deepEqual(refused(await off(2)), busy); grants.delete('fixture');
  assert.equal((await off(2)).status, 200); assert.equal((await off(2, false)).status, 200); assert.equal((await remove()).status, 200); assert.deepEqual(world.numbers(), [1]);
});
test('a removal that stops in the middle leaves the connection and its rows', async t => {
  const world = await several(t, { hosts: false }), { call, store, unchanged } = world;
  for (const on of ["DELETE ON settings WHEN OLD.key='proxmox_token_status:2'", "INSERT ON audit_events WHEN NEW.event='proxmox_connection_removed'"]) {
    const revision = await revisionOf(world, 2); store.db.exec(`CREATE TEMP TRIGGER stop_here BEFORE ${on} BEGIN SELECT RAISE(ABORT,'stopped here'); END`);
    const answer = await unchanged(() => call('/proxmox/connections/2', 'DELETE', { revision })); store.db.exec('DROP TRIGGER stop_here'); assert.equal(answer.status, 500, on);
  }
  assert.ok(sealedConnection(store, 2)); assert.ok(store.setting(syncKey(2)));
});
test('a removed connection is not written by what was read through it before', async t => {
  const world = await several(t, { hosts: false }), { call, fakes, store, all } = world; let release; const gate = new Promise(resolve => { release = resolve; });
  fakes[1].answer = async () => { await gate; return false; };
  const held = [call('/proxmox/connections/2/sync', 'POST', {}), call('/proxmox/connections/2/status')]; await until(() => fakes[1].requests.length >= 2);
  assert.equal((await call('/proxmox/connections/2', 'DELETE', { revision: await revisionOf(world, 2) })).status, 200); const before = all(); release();
  for (const answer of await Promise.all(held)) assert.deepEqual(refused(answer), [409, 'proxmox_settings_changed']); assert.equal(all(), before); assert.equal(store.setting(syncKey(2)), undefined);
});
test('none of these requests is for anybody but a signed-in administrator, and none before the first setup is over', async t => {
  const world = await several(t), { call, store, unchanged } = world, origin = 'https://connection-tests.example', base = `http://127.0.0.1:${world.server.address().port}/api/v1/admin/proxmox/connections`;
  await unchanged(async () => { for (const [path, method] of [['', 'POST'], ['/2', 'PUT'], ['/2', 'DELETE'], ['/2/sync', 'POST'], ['/2/status', 'GET'], ['/2/vms', 'GET'], ['/2/console-permission', 'POST']]) assert.equal((await fetch(base + path, { method, headers: { Origin: origin, 'Content-Type': 'application/json' }, ...(method === 'GET' ? {} : { body: '{}' }) })).status, 401, method + path); });
  for (const [path, method, data] of [['', 'GET'], ['/0', 'PUT', {}], ['/01/sync', 'POST', {}], ['/-1', 'DELETE', {}], ['/2/sync', 'GET'], ['/2/power', 'POST', {}], ['/2', 'POST', {}]]) assert.equal((await call('/proxmox/connections' + path, method, data)).status, 404, method + path);
  store.keepSetting('proxmox_initialized', '0'); assert.equal((await call('/proxmox/connections/2/sync', 'POST', {})).status, 200, 'a check ends the first setup'); assert.equal(store.setting('proxmox_initialized'), '1');
});
