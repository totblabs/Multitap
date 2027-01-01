// Another address for the Proxmox of the registered desktops (docs/design-multi-proxmox.md chapter 11 item 5, and P17): found there
// first, by the unique ID of each VM, and the token goes only where the same certificate answers. Against Proxmox nodes over
// real TLS (fixtures/proxmox-node.mjs): the old one and the new one differ in their port.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer, rootCertificates } from 'node:tls';
import { nodeCertificate } from './fixtures/node-certificate.mjs';
import { adminServer, machine, proxmoxNode, secret, tokenId, uuidOf } from './fixtures/proxmox-node.mjs';
import { missingConfirmation, sameConfirmation, sameProxmox } from '../src/proxmox-address.mjs';
import { Proxmox, tokenMoves, validateProxmox } from '../src/proxmox.mjs';

const pinned = nodeCertificate('pve-a.fixture'), stranger = nodeCertificate('pve-a.fixture'), named = nodeCertificate('pve-ca.fixture', { address: '127.0.0.1' });
const pin = { ca: pinned.cert, fingerprint: pinned.fingerprint };
const refused = answer => [answer.status, answer.body.error?.code];

// The old node with every registered VM, the new node beside it, and the connection saved and checked at the old one.
async function two(t, { vmids = [101, 102, 103], vms, material = pinned, next = pinned, trust = pin, rights, tokens, connect = [], proxmox } = {}) {
  const old = await proxmoxNode(t, material, { vms: vmids.map(vmid => machine(vmid)) });
  const fresh = await proxmoxNode(t, next, { vms: vms ?? vmids.map(vmid => machine(vmid)), ...(rights ? { rights } : {}), ...(tokens ? { tokens } : {}) });
  const admin = await adminServer(t, { vmids, ...(proxmox ? { proxmox } : {}) });
  for (const vmid of connect) admin.connected.add('pve-' + vmid);
  assert.equal((await admin.call('/proxmox', 'PUT', { endpoint: old.endpoint, tokenId, secret, ...trust })).status, 200);
  assert.equal((await admin.call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'ok');
  const seen = async () => (await admin.call('/inventory')).body.proxmox;
  // As the page does it: the address, the revision it saw, and nothing about the token.
  const change = async (extra = {}) => admin.call('/proxmox', 'PUT', { endpoint: fresh.endpoint, tokenId, revision: (await seen()).revision, ...extra });
  return { old, fresh, ...admin, seen, change };
}
// Nothing of a refused change stays.
async function untouched({ store, kept }, action) {
  const before = [store.setting('proxmox'), store.setting('proxmox_sync'), kept()], answer = await action();
  assert.deepEqual([store.setting('proxmox'), store.setting('proxmox_sync'), kept()], before);
  return answer;
}

test('a new address with the same pinned certificate: every desktop is found there, and only the address changes', async t => {
  const world = await two(t, { connect: [101] }), { fresh, old, change, connection, kept, seen, call } = world;
  const before = kept(), stored = connection();
  assert.equal((await seen()).tokenMoves, true);
  const answer = await change();
  assert.equal(answer.status, 200, JSON.stringify(answer.body));
  assert.deepEqual([answer.body.found, answer.body.total], [3, 3]);
  assert.deepEqual([answer.body.proxmox.endpoint, answer.body.proxmox.state, answer.body.proxmox.unavailableCount], [fresh.endpoint, 'ok', 0]);
  assert.deepEqual(connection(), { ...stored, endpoint: fresh.endpoint }, 'the token, the certificate and the expiry went along');
  assert.equal(kept(), before);
  const asked = old.requests.length;
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'ok');
  assert.equal(old.requests.length, asked, 'the old address is not asked any more');
});
test('the old Proxmox being down does not matter', async t => {
  const { old, change } = await two(t);
  await old.stop();
  assert.equal((await change()).body.found, 3);
});
test('what was looked for in vain at the old address is looked for at the new one', async t => {
  const { old, fresh, change, call, places } = await two(t);
  old.vms = old.vms.filter(vm => vm.vmid !== 102);
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.unavailable, 1, 'not there, and not asked again for ten minutes');
  assert.equal((await change()).status, 200);
  fresh.vms = fresh.vms.map(vm => vm.vmid === 102 ? { ...vm, node: 'pve-b' } : vm);
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.unavailable, 0);
  assert.equal(places()['pve-102'], 'pve-b:102');
});
test('a lookup that is still running at the old address leaves nothing behind', async t => {
  let held = null, release; const gate = new Promise(resolve => { release = resolve; });
  const proxmox = new Proxmox(), ask = proxmox.call.bind(proxmox);
  proxmox.call = async (config, path, ...rest) => { const answer = await ask(config, path, ...rest); if (held && path.startsWith('/cluster') && config.endpoint === held.endpoint) { held.waiting = true; await gate; } return answer; };
  const { old, fresh, change, call, places } = await two(t, { proxmox });
  old.vms = old.vms.filter(vm => vm.vmid !== 102); held = { endpoint: old.endpoint };
  const before = call('/proxmox/sync', 'POST', {});
  while (!held.waiting) await new Promise(resolve => setTimeout(resolve, 5));
  assert.equal((await change()).status, 200);
  release(); await before;
  fresh.vms = fresh.vms.map(vm => vm.vmid === 102 ? { ...vm, node: 'pve-b' } : vm);
  await new Promise(resolve => setTimeout(resolve, 20));
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.unavailable, 0);
  assert.equal(places()['pve-102'], 'pve-b:102', 'looked for at the new address at once');
});
test('the token stays here while another certificate answers at the new address', async t => {
  const world = await two(t, { next: stranger });
  const answer = await untouched(world, () => world.change());
  assert.deepEqual(refused(answer), [502, 'proxmox_certificate_error']);
  assert.deepEqual(world.fresh.requests, []);
});
test('nothing at all is sent before the certificate was accepted', async t => {
  for (const maxVersion of ['TLSv1.2', 'TLSv1.3']) {
    let bytes = 0;
    const server = createServer({ cert: stranger.cert, key: stranger.key, maxVersion }, socket => { socket.on('data', chunk => { bytes += chunk.length; }); socket.on('error', () => {}); });
    server.on('tlsClientError', () => {});
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    const endpoint = 'https://127.0.0.1:' + server.address().port, ask = trust => new Proxmox().call({ endpoint, tokenId, secret, ...trust }, '/access/permissions', 'GET', '', { signal: AbortSignal.timeout(400) });
    for (const trust of [pin, { ca: pinned.cert }, { ca: stranger.cert }, {}]) for (let round = 0; round < 10; round++) await assert.rejects(ask(trust), { code: 'proxmox_certificate_error' });
    assert.equal(bytes, 0, maxVersion);
    await assert.rejects(ask({ ca: stranger.cert, fingerprint: stranger.fingerprint }), { code: 'proxmox_unreachable' });
    assert.ok(bytes > 0, 'with the right pin the request is sent (this listener never answers)');
    await new Promise(resolve => { server.close(resolve); server.unref(); setTimeout(resolve, 200); });
  }
});
test('a CA of one\'s own takes the token along, a public certificate does not', async t => {
  const own = await two(t, { material: named, next: named, trust: { ca: named.cert } });
  assert.equal((await own.change()).body.found, 3);
  const pem = rootCertificates[0];
  for (const [ca, moves] of [['', false], [pem, false], [pem.replace(/\n/g, '\r\n') + '\n', false], [named.cert + pem, false], [named.cert + pem.replaceAll(' CERTIFICATE', ' TRUSTED CERTIFICATE'), false], [named.cert, true]]) assert.equal(tokenMoves({ ca }), moves, String(moves));
  const previous = { endpoint: 'https://old.example:8006', tokenId, secret, ca: '', expiresAt: null };
  assert.throws(() => validateProxmox({ endpoint: 'https://new.example:8006', tokenId }, previous), { code: 'proxmox_secret_required' });
  const pinnedBefore = { ...previous, ...pin };
  assert.equal(validateProxmox({ endpoint: 'https://new.example:8006', tokenId }, pinnedBefore).fingerprint, pinned.fingerprint);
  for (const other of [{ ca: stranger.cert, fingerprint: stranger.fingerprint }, { ca: stranger.cert }, { ca: '' }, { fingerprint: '' }, { tokenId: 'somebody@pve!else' }]) {
    assert.throws(() => validateProxmox({ endpoint: 'https://new.example:8006', tokenId, ...other }, pinnedBefore), { code: 'proxmox_secret_required' }, JSON.stringify(Object.keys(other)));
  }
});
test('some of the desktops only: their names are asked about first, and the others stay where they are', async t => {
  const world = await two(t, { vms: [machine(101)] });
  const { change, places, store, seen, fresh } = world;
  const question = await untouched(world, () => change());
  assert.deepEqual(refused(question), [409, 'proxmox_address_some_missing']);
  const details = question.body.error.details;
  assert.deepEqual([details.found, details.total, details.missing], [1, 3, [{ id: 'pve-102', name: '데스크톱 102', reason: 'gone' }, { id: 'pve-103', name: '데스크톱 103', reason: 'gone' }]]);
  // A confirmation is for what was shown, nothing else.
  const wrong = await untouched(world, () => change({ confirmMissing: '0'.repeat(32) }));
  assert.deepEqual(refused(wrong), [409, 'proxmox_address_some_missing']);
  fresh.vms = [machine(102)];
  const changed = await untouched(world, () => change({ confirmMissing: details.confirm }));
  assert.deepEqual(refused(changed), [409, 'proxmox_address_some_missing'], 'others are missing now: asked again');
  fresh.vms = [machine(101)];
  const before = places(), assignments = store.db.prepare('SELECT count(*) n FROM assignments').get().n;
  const done = await change({ confirmMissing: details.confirm });
  assert.deepEqual([done.status, done.body.found, done.body.total], [200, 1, 3]);
  assert.deepEqual(places(), before); assert.equal(store.db.prepare('SELECT count(*) n FROM assignments').get().n, assignments);
  const said = await seen();
  assert.deepEqual([said.endpoint, said.state, said.vmCount, said.unavailableCount], [fresh.endpoint, 'ok', 3, 2]);
});
test('none of the desktops: refused, whatever was confirmed', async t => {
  const world = await two(t, { vms: [machine(101, { uuid: uuidOf(901) }), machine(500, { uuid: uuidOf(902) })] });
  for (const extra of [{}, { confirmMissing: '0'.repeat(32) }]) {
    const answer = await untouched(world, () => world.change(extra));
    assert.deepEqual(refused(answer), [409, 'proxmox_address_no_desktops']);
    assert.deepEqual([answer.body.error.details.found, answer.body.error.details.total, answer.body.error.details.confirm], [0, 3, undefined]);
  }
});
test('a VM that is off while its Host is connected is a copy and does not count', async t => {
  const world = await two(t, { vmids: [101, 102], vms: [machine(101, { status: 'stopped' }), machine(102, { status: 'stopped' })], connect: [101] });
  const answer = await untouched(world, () => world.change());
  assert.deepEqual(refused(answer), [409, 'proxmox_address_some_missing']);
  assert.deepEqual(answer.body.error.details.missing, [{ id: 'pve-101', name: '데스크톱 101', reason: 'off' }], '102 is off and its Host is not connected: that is its VM');
  // The running one under another VM ID is the VM, the copy beside it is not.
  world.fresh.vms.push(machine(201, { uuid: uuidOf(101), node: 'pve-b' }));
  assert.equal((await world.change()).status, 200);
  assert.deepEqual(world.places(), { 'pve-101': 'pve-b:201', 'pve-102': 'pve-a:102' });
});
test('an off copy elsewhere, and two running ones, are not taken for the VM', async t => {
  const world = await two(t, { vmids: [101, 102, 103], connect: [101, 102], vms: [machine(103),
    machine(201, { uuid: uuidOf(101), status: 'stopped' }), machine(202, { uuid: uuidOf(102) }), machine(203, { uuid: uuidOf(102) })] });
  const answer = await untouched(world, () => world.change());
  assert.deepEqual(answer.body.error.details.missing.map(({ id, reason }) => [id, reason]), [['pve-101', 'off'], ['pve-102', 'several']]);
});
test('another machine at the place of a missing desktop: nothing to agree to, whatever is sent', async t => {
  const world = await two(t, { vms: [machine(101), machine(102, { uuid: uuidOf(777) }), machine(103, { status: 'stopped' })], connect: [102, 103] }), { change, connected, fresh, call, store } = world;
  const answer = await untouched(world, () => change()), details = answer.body.error.details;
  assert.deepEqual(refused(answer), [409, 'proxmox_address_some_missing']);
  assert.deepEqual([details.missing.map(({ id, reason }) => [id, reason]), details.confirm], [[['pve-102', 'other'], ['pve-103', 'off']], undefined]);
  const agreed = missingConfirmation(fresh.endpoint, details.missing.map(({ id, reason }) => ({ desktopId: id, reason })));
  assert.deepEqual(refused(await untouched(world, () => change({ confirmMissing: agreed }))), [409, 'proxmox_address_some_missing']);
  assert.deepEqual(refused(await untouched(world, () => call('/proxmox', 'PUT', { endpoint: fresh.endpoint, tokenId, confirmMissing: agreed }))), [409, 'proxmox_has_linked_desktops']);
  // What the page says to do first: the original of the copy off, and the Host of the desktop without a VM deleted.
  connected.delete('pve-103'); store.db.exec("UPDATE hosts SET revoked=1 WHERE desktop_id='pve-102'");
  const done = await change();
  assert.deepEqual([done.status, done.body.found, done.body.total], [200, 2, 2]);
});
test('a token that sees some VMs only, and the number belongs to another VM: that is said, not that it could not be read', async t => {
  const world = await two(t, { vms: [machine(101), machine(102, { uuid: uuidOf(777) })], vmids: [101, 102], rights: { '/vms': {}, '/vms/101': { 'VM.Audit': 1 }, '/vms/102': { 'VM.Audit': 1 } } });
  assert.deepEqual((await untouched(world, () => world.change())).body.error.details.missing.map(row => row.reason), ['other']);
});
test('two desktops with one UUID: every VM is read once, and one VM is not two desktops', async t => {
  const one = uuidOf(101), same = ({ store }) => { store.db.prepare("UPDATE desktops SET pve_machine_uuid=? WHERE id='pve-102'").run(one); store.db.prepare("UPDATE hosts SET machine_uuid=? WHERE desktop_id='pve-102'").run(one); };
  const both = await two(t, { vmids: [101, 102, 103], vms: [machine(103), machine(201, { uuid: one }), machine(202, { uuid: one })], connect: [101, 102] }); same(both);
  const answer = await untouched(both, () => both.change());
  assert.deepEqual(refused(answer), [409, 'proxmox_address_some_missing']);
  assert.deepEqual(answer.body.error.details.missing.map(row => row.reason), ['several', 'several']);
  const single = await two(t, { vmids: [101, 102, 103], vms: [machine(103), machine(201, { uuid: one })] }); same(single);
  assert.deepEqual((await untouched(single, () => single.change())).body.error.details.missing.map(row => row.reason), ['taken', 'taken']);
});
test('the places follow what was found: another node, another VM ID, numbers swapped', async t => {
  const world = await two(t, { vms: [machine(102, { uuid: uuidOf(101), node: 'pve-new' }), machine(101, { uuid: uuidOf(102) }), machine(300, { uuid: uuidOf(103), node: 'pve-new' })] });
  const { change, places, kept, store, call } = world;
  store.db.prepare("UPDATE desktops SET name='VM 103',description='Proxmox VM 103' WHERE id='pve-103'").run();
  const hosts = JSON.parse(kept()).hosts, assignments = JSON.parse(kept()).assignments;
  const answer = await change();
  assert.deepEqual([answer.status, answer.body.found], [200, 3], JSON.stringify(answer.body));
  assert.deepEqual(places(), { 'pve-101': 'pve-new:102', 'pve-102': 'pve-a:101', 'pve-103': 'pve-new:300' });
  assert.deepEqual([JSON.parse(kept()).hosts, JSON.parse(kept()).assignments], [hosts, assignments]);
  const row = store.db.prepare("SELECT name,description FROM desktops WHERE id='pve-103'").get();
  assert.deepEqual([row.name, row.description], ['VM 300', 'Proxmox VM 300']);
  assert.deepEqual(store.db.prepare("SELECT subject FROM audit_events WHERE event='desktop_vm_relocated' ORDER BY id").all().map(value => value.subject),
    ['pve-101:pve-a:101:pve-new:102', 'pve-102:pve-a:102:pve-a:101', 'pve-103:pve-a:103:pve-new:300']);
  const after = (await call('/proxmox/sync', 'POST', {})).body;
  assert.deepEqual([after.proxmox.state, after.unavailable], ['ok', 0]);
});
test('a VM under the number of a desktop that was not found keeps its desktop out as well', async t => {
  const world = await two(t, { vmids: [101, 102, 103], vms: [machine(102, { uuid: uuidOf(101) }), machine(103)] });
  const answer = await untouched(world, () => world.change());
  assert.deepEqual(answer.body.error.details.missing.map(({ id, reason }) => [id, reason]), [['pve-101', 'taken'], ['pve-102', 'other']]);
});
test('old VM rows without a Host, shown nowhere, do not block a new address', async t => {
  const world = await two(t, { vmids: [101], vms: [machine(300, { uuid: uuidOf(101) })] }), { store, change, places } = world;
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at,pve_vmid,pve_available,pve_node) VALUES('pve-300','옛 VM','vm','','Windows',1,1,300,1,'pve-a')").run();
  assert.equal((await change()).status, 200);
  assert.deepEqual(places(), { 'pve-101': 'pve-a:300', 'pve-300': null }, 'its number is free, the row stays');
  // No desktop is registered at all: there is nothing to look for.
  const alone = await adminServer(t), node = await proxmoxNode(t, pinned);
  alone.store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at,pve_vmid,pve_available,pve_node) VALUES('pve-300','옛 VM','vm','','Windows',1,1,300,1,'pve-a')").run();
  await alone.call('/proxmox', 'PUT', { endpoint: 'https://127.0.0.1:9', tokenId, secret, ...pin });
  const saved = await alone.call('/proxmox', 'PUT', { endpoint: node.endpoint, tokenId, secret, ...pin });
  assert.deepEqual([saved.status, saved.body.proxmox.state], [200, 'unchecked']); assert.deepEqual(node.requests, []);
});
test('what is wrong at the new address is told, and nothing is saved', async t => {
  const dead = await two(t); await dead.fresh.stop();
  assert.deepEqual(refused(await untouched(dead, () => dead.change())), [502, 'proxmox_unreachable']);
  const other = await two(t, { tokens: {} });
  assert.deepEqual(refused(await untouched(other, () => other.change())), [502, 'proxmox_permission_denied']);
  const blind = await two(t, { rights: { '/vms': {} } });
  assert.deepEqual(refused(await untouched(blind, () => blind.change())), [502, 'proxmox_audit_missing']);
  const young = nodeCertificate('pve-young.fixture', { from: Date.now() + 5 * 86400000 }), early = await two(t, { next: young });
  assert.deepEqual(refused(await untouched(early, () => early.change({ secret, ca: young.cert, fingerprint: young.fingerprint }))), [502, 'proxmox_clock_wrong']);
});
test('a token that sees some VMs only: what it does not see is not called gone', async t => {
  const one = { 'VM.Audit': 1, 'VM.PowerMgmt': 1 }, world = await two(t, { vmids: [101, 102], rights: { '/vms': {}, '/vms/101': one } });
  const answer = await untouched(world, () => world.change());
  assert.deepEqual(answer.body.error.details.missing.map(({ id, reason }) => [id, reason]), [['pve-102', 'unread']]);
});
test('something that changed while the new address was read stops the save', async t => {
  const { store, call, old, fresh, seen } = await two(t);
  const proxmoxBefore = (await seen()).revision, slow = fresh.rights;
  // Another administrator saves while the new address answers.
  let other = null;
  Object.defineProperty(fresh, 'rights', { get: () => { other ??= call('/proxmox', 'PUT', { endpoint: old.endpoint, tokenId, secret: 'meanwhile-fixture-secret', ...pin }); return slow; } });
  fresh.slow = () => other;
  const answer = await call('/proxmox', 'PUT', { endpoint: fresh.endpoint, tokenId, revision: proxmoxBefore });
  assert.deepEqual(refused(answer), [409, 'proxmox_connection_changed']); assert.equal((await other).status, 200);
  assert.equal((await seen()).endpoint, old.endpoint); assert.ok(store.setting('proxmox'));
});
test('a desktop registered or removed while the new address was read stops the save', async t => {
  const { store, call, old, fresh, seen } = await two(t), before = (await seen()).revision, slow = fresh.rights;
  Object.defineProperty(fresh, 'rights', { get: () => { store.db.exec("UPDATE hosts SET revoked=1 WHERE desktop_id='pve-102'"); return slow; } });
  const answer = await call('/proxmox', 'PUT', { endpoint: fresh.endpoint, tokenId, revision: before });
  assert.deepEqual(refused(answer), [409, 'host_registration_changed']);
  assert.deepEqual([(await seen()).endpoint, (await seen()).revision], [old.endpoint, before]);
});
test('a page from before 1.2.136 (no revision) gets the words it knows', async t => {
  const world = await two(t, { vmids: [101, 102], vms: [machine(101)] }), { call, fresh } = world;
  const body = { endpoint: fresh.endpoint, tokenId, secret, ...pin };
  assert.deepEqual(refused(await untouched(world, () => call('/proxmox', 'PUT', body))), [409, 'proxmox_has_linked_desktops']);
  fresh.vms = [];
  assert.deepEqual(refused(await untouched(world, () => call('/proxmox', 'PUT', body))), [409, 'proxmox_has_linked_desktops']);
  fresh.vms = [machine(101), machine(102)];
  assert.equal((await call('/proxmox', 'PUT', body)).status, 200, 'the reconnect block of the same Proxmox at its new address');
});
test('whether an added Proxmox is one that is there already: node, VM ID and UUID of a VM all equal, the authority only told beside it', () => {
  const at = (node, vmid, name = '') => ({ node, vmid, name }), index = machines => ({ machines: new Map(Object.entries(machines)) }), target = (node, vmid, expectedUuid) => ({ node, vmid, expectedUuid });
  const added = index({ u1: [at('pve', 101)], u2: [at('pve', 102)], u3: [at('b', 103), at('b', 203)] }), other = (n, targets, more) => ({ n, name: 'n' + n, ca: '', targets, index: null, ...more });
  // The same number with another UUID, the same UUID on another node (a VM that was moved or copied there): another Proxmox.
  assert.deepEqual(sameProxmox(added, 'ca', [other(1, [target('pve', 101, 'x1'), target('a', 102, 'u2')], { ca: 'ca' })]), [], 'a node that left the cluster keeps its authority');
  assert.deepEqual(sameProxmox(added, 'ca', [other(1, [target('pve', 101, 'u1'), target('pve', 999, 'u9')], { ca: 'ca' }), other(2, [], { index: index({ u2: [at('pve', 102)], u3: [at('b', 103), at('b', 203)] }) })]),
    [{ connection: 2, name: 'n2', same: 3, of: 3, sameCa: false }, { connection: 1, name: 'n1', same: 1, of: 2, sameCa: true }]);
  // Nothing to compare with: nothing is claimed.
  assert.deepEqual(sameProxmox(null, '', [other(1, [target('pve', 101, 'u1')])]), []); assert.deepEqual(sameProxmox(added, '', [other(1, [])]), []);
  const found = [{ connection: 2 }, { connection: 1 }]; assert.equal(sameConfirmation('https://a:8006', found), sameConfirmation('https://a:8006', [...found].reverse())); assert.notEqual(sameConfirmation('https://a:8006', found), sameConfirmation('https://b:8006', found)); assert.notEqual(sameConfirmation('https://a:8006', found), sameConfirmation('https://a:8006', found.slice(1)));
});
