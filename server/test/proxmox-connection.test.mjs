// The one connection to Proxmox: what it says about itself when it is not well (docs/design-multi-proxmox.md chapter 11, items 4, 6
// and 9) and how it is saved (chapter 2.1). Against a Proxmox node over real TLS (fixtures/proxmox-node.mjs).
import test from 'node:test';
import assert from 'node:assert/strict';
import { nodeCertificate } from './fixtures/node-certificate.mjs';
import { adminServer, fullRights, machine, proxmoxNode, secret, tokenId, uuidOf } from './fixtures/proxmox-node.mjs';
import { HttpError } from '../src/errors.mjs';
import { HostVmLookup } from '../src/host-vm-lookup.mjs';
import { PowerControl } from '../src/power.mjs';
import { Proxmox } from '../src/proxmox.mjs';

const material = nodeCertificate('pve-a.fixture'), other = nodeCertificate('pve-renewed.fixture');
const input = (node, extra = {}) => ({ endpoint: node.endpoint, tokenId, secret, ca: material.cert, fingerprint: material.fingerprint, ...extra });
const later = () => new Promise(resolve => setTimeout(resolve, 5));
// A server with its Proxmox connected and checked, and the registered VMs on it.
async function connected(t, { vmids = [101, 102], rights } = {}) {
  const node = await proxmoxNode(t, material, { vms: vmids.map(vmid => machine(vmid)), rights });
  const admin = await adminServer(t, { vmids });
  const saved = await admin.call('/proxmox', 'PUT', input(node));
  assert.equal(saved.status, 200, JSON.stringify(saved.body));
  return { node, ...admin };
}

// Item 4.
for (const [name, code, spoil] of [
  ['the node is down', 'proxmox_unreachable', node => node.stop()],
  ['the token is refused (expired or deleted)', 'proxmox_permission_denied', node => { node.tokens = {}; }],
  ['Proxmox shows another certificate', 'proxmox_certificate_error', node => node.present(other)],
  ['something before Proxmox answers for it', 'proxmox_request_failed', node => { node.status = 503; }],
]) test('no registered VM can be read because ' + name + ': the connection is not called connected', async t => {
  const { node, call, kept } = await connected(t);
  const good = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([good.state, good.errorCode, good.vmCount, good.unavailableCount], ['ok', null, 2, 0]);
  const before = kept(); await later(); await spoil(node);
  const answer = await call('/proxmox/sync', 'POST', {});
  assert.equal(answer.status, 200, 'the page gets the state, and its list stays');
  assert.equal(answer.body.unavailable, 2);
  for (const said of [answer.body.proxmox, (await call('/inventory')).body.proxmox]) {
    assert.deepEqual([said.state, said.errorCode, said.vmCount, said.unavailableCount], ['error', code, 2, 2]);
    assert.equal(said.checkedAt, good.checkedAt, 'when Proxmox last answered stays');
    assert.ok(said.attemptedAt > good.checkedAt);
  }
  assert.equal(kept(), before, 'desktops, assignments and Hosts are untouched');
});
test('a connection in error is connected again with the next answer', async t => {
  const { node, call } = await connected(t, { vmids: [101] });
  node.tokens = {};
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'error');
  node.tokens = { [tokenId]: secret };
  const again = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([again.state, again.errorCode, again.unavailableCount], ['ok', null, 0]);
});
test('what the rounds in the background read is told without a check: gone, and back again', async t => {
  const { node, store, vault, call } = await connected(t), power = new PowerControl({ store, vault, proxmox: new Proxmox(), cacheMs: 0 }), state = async () => { const proxmox = (await call('/resources')).body.proxmoxConnection, page = (await call('/inventory')).body.proxmox; assert.deepEqual([page.state, page.errorCode, page.checkedAt], [proxmox.state, proxmox.errorCode, proxmox.checkedAt]); return proxmox; };
  const until = async wanted => { for (let i = 0; i < 100; i++) { const said = await state(); if (said.state === wanted) return said; await later(); await power.refresh({ maxAgeMs: 0 }); } assert.fail('never ' + wanted); };
  const good = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.equal((await until('ok')).checkedAt, good.checkedAt);
  node.tokens = {};
  const gone = await until('error');
  assert.deepEqual([gone.errorCode, gone.checkedAt, gone.unavailableCount], ['proxmox_permission_denied', good.checkedAt, 2]);
  // A check that says so itself, and then Proxmox answers again with nobody checking.
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'error');
  node.tokens = { [tokenId]: secret };
  const back = await until('ok');
  assert.ok(back.checkedAt > good.checkedAt); assert.deepEqual([back.errorCode, back.unavailableCount], [null, 0]);
  // One VM that cannot be read is no reason to call the connection broken.
  node.vms = [machine(102)];
  for (let i = 0; i < 5; i++) { await later(); await power.refresh({ maxAgeMs: 0 }); assert.equal((await state()).state, 'ok'); }
});
test('one round without an answer is a pause, the second in a row is told', async t => {
  const { node, store, vault, call } = await connected(t), power = new PowerControl({ store, vault, proxmox: new Proxmox(), cacheMs: 0 });
  const round = async tokens => { node.tokens = tokens; await later(); await power.refresh({ maxAgeMs: 0 }); return (await call('/inventory')).body.proxmox.state; };
  const on = { [tokenId]: secret };
  await call('/proxmox/sync', 'POST', {});
  assert.deepEqual([await round({}), await round(on), await round({}), await round({}), await round({}), await round(on), await round({})], ['ok', 'ok', 'ok', 'error', 'error', 'ok', 'ok']);
  // A check that got its answer in between ends the row as well.
  node.tokens = on; await later(); assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'ok');
  assert.deepEqual([await round({}), await round({})], ['ok', 'error']);
});
test('a check made while the clock was ahead does not hold the page red after the clock is right', async t => {
  const { node, store, vault, call } = await connected(t), power = new PowerControl({ store, vault, proxmox: new Proxmox(), cacheMs: 0 }), real = Date.now;
  await call('/proxmox/sync', 'POST', {});
  node.tokens = {}; Date.now = () => real() + 3600000;
  try { assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'error'); } finally { Date.now = real; }
  assert.equal((await call('/inventory')).body.proxmox.state, 'error');
  node.tokens = { [tokenId]: secret }; await power.refresh({ maxAgeMs: 0 });
  assert.equal((await call('/inventory')).body.proxmox.state, 'ok');
});
test('Proxmox answers and no VM can be read in time: the node of the VMs, not the address', async t => {
  const proxmox = new Proxmox(), ask = proxmox.call.bind(proxmox); let late = false;
  proxmox.call = (config, path, ...rest) => late && path.startsWith('/nodes/') ? Promise.reject(new HttpError(502, 'proxmox_unreachable')) : ask(config, path, ...rest);
  const node = await proxmoxNode(t, material, { vms: [machine(101)] }), admin = await adminServer(t, { vmids: [101], proxmox });
  await admin.call('/proxmox', 'PUT', input(node)); await admin.call('/proxmox/sync', 'POST', {});
  late = true;
  const said = (await admin.call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.vmAccess], ['error', 'proxmox_vms_unread', 'all']);
});
test('Proxmox answering that a VM is gone is an answer: connected, with the count', async t => {
  const { node, call } = await connected(t);
  node.vms = [machine(102)];
  let said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.unavailableCount], ['ok', null, 1], 'some read');
  node.vms = [];
  said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.unavailableCount], ['ok', null, 2], 'all gone, and Proxmox said so');
  node.vms = [machine(101, { uuid: uuidOf(999) }), machine(102, { uuid: uuidOf(998) })];
  said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.unavailableCount], ['ok', null, 2], 'other VMs under their numbers');
});

// Item 6.
test('a token that may not see any VM does not pass as connected', async t => {
  for (const rights of [{ '/vms': {} }, { '/': { 'Sys.Audit': 1 }, '/vms': { 'VM.PowerMgmt': 1 } }, { '/vms': { 'VM.Audit': 0 } }]) {
    const { call } = await connected(t, { vmids: [], rights });
    const answer = await call('/proxmox/sync', 'POST', {});
    assert.deepEqual([answer.status, answer.body.error.code], [502, 'proxmox_audit_missing'], JSON.stringify(rights));
    const page = (await call('/inventory')).body.proxmox;
    assert.deepEqual([page.state, page.errorCode, page.vmAccess, page.checkedAt], ['error', 'proxmox_audit_missing', 'none', null]);
    assert.equal((await call('/inventory')).body.onboarding.proxmoxRequired, true);
  }
});
test('registered VMs the token may not see: an error that names the right, not the token', async t => {
  const { node, call } = await connected(t);
  assert.equal((await call('/proxmox/sync', 'POST', {})).body.proxmox.state, 'ok');
  node.rights = { '/vms': {} };
  const said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.vmAccess], ['error', 'proxmox_audit_missing', 'none']);
});
test('a token with rights on some VMs only (a pool, one VM) goes on working, and it is told', async t => {
  const one = { 'VM.Audit': 0, 'VM.PowerMgmt': 0, 'VM.Console': 0 };
  const { call } = await connected(t, { vmids: [101], rights: { '/vms': {}, '/vms/101': one } });
  const said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.errorCode, said.unavailableCount, said.vmAccess, said.powerPrivilege], ['ok', null, 0, 'some', 'granted']);
  const none = await connected(t, { vmids: [], rights: { '/vms': {}, '/vms/300': one } });
  const empty = await none.call('/proxmox/sync', 'POST', {});
  assert.deepEqual([empty.status, empty.body.proxmox.state, empty.body.proxmox.vmAccess], [200, 'ok', 'some'], 'nothing registered yet');
});
test('a token that may look but not switch says so', async t => {
  const { node, call } = await connected(t, { vmids: [101], rights: { '/vms': { 'VM.Audit': 1 } } });
  let said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.vmAccess, said.powerPrivilege], ['ok', 'all', 'missing']);
  // The right on the registered VM itself is enough for it.
  node.rights = { '/vms': { 'VM.Audit': 1 }, '/vms/101': { 'VM.Audit': 1, 'VM.PowerMgmt': 1 } };
  said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.equal(said.powerPrivilege, 'granted');
  node.rights = fullRights;
  said = (await call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.vmAccess, said.powerPrivilege], ['all', 'granted']);
});
test('the rights could not be read: nothing is claimed, and the VMs that were read stay connected', async t => {
  const proxmox = new Proxmox(), call = proxmox.call.bind(proxmox);
  let refuse = path => path.startsWith('/access/permissions');
  proxmox.call = (config, path, ...rest) => refuse(path) ? call(config, '/version', ...rest) : call(config, path, ...rest);
  const node = await proxmoxNode(t, material, { vms: [machine(101)], rights: { '/vms': { 'VM.Audit': 1 } } });
  const admin = await adminServer(t, { vmids: [101], proxmox });
  await admin.call('/proxmox', 'PUT', input(node));
  let said = (await admin.call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.vmAccess, said.powerPrivilege], ['ok', 'unknown', 'unknown']);
  refuse = path => path === '/access/permissions';
  said = (await admin.call('/proxmox/sync', 'POST', {})).body.proxmox;
  assert.deepEqual([said.state, said.vmAccess, said.powerPrivilege], ['ok', 'all', 'unknown'], 'only the whole list was refused');
});
test('a VM the token may not see is not called absent', async t => {
  const node = await proxmoxNode(t, material, { vms: [machine(101), machine(102)], rights: { '/vms': {}, '/vms/101': { 'VM.Audit': 1 } } });
  const proxmox = new Proxmox(), config = { ...input(node), expiresAt: null };
  const lookup = new HostVmLookup({ proxmox }), createdAt = Date.now() - 1000;
  await lookup.refresh('r1', config, [{ uuid: uuidOf(102), createdAt }]);
  assert.equal(lookup.view('r1', uuidOf(101), createdAt).state, 'matched');
  assert.deepEqual(lookup.view('r1', uuidOf(102), createdAt), { state: 'unavailable', errorCode: 'proxmox_permission_denied' });
  assert.equal(lookup.places('r1', uuidOf(102)), null, 'and its desktop did not leave its place (desktop-kind.mjs)');
  node.rights = fullRights;
  await lookup.refresh('r2', config, [{ uuid: uuidOf(103), createdAt }]);
  const whole = new HostVmLookup({ proxmox });
  await whole.refresh('r2', config, [{ uuid: uuidOf(103), createdAt }]);
  assert.deepEqual(whole.view('r2', uuidOf(103), createdAt), { state: 'not_found' }, 'a whole read still says it');
  assert.deepEqual([whole.places('r2', uuidOf(103)), whole.places('r2', uuidOf(102)).map(vm => vm.vmid)], [[], [102]]);
});

// Item 9.
test('a clock that is behind is told as the clock, not as a changed certificate', async t => {
  const young = nodeCertificate('pve-young.fixture', { from: Date.now() + 5 * 86400000 });
  const node = await proxmoxNode(t, young, { vms: [machine(101)] });
  for (const pin of [young.fingerprint, '']) for (const vmids of [[101], []]) {
    const { call } = await adminServer(t, { vmids });
    await call('/proxmox', 'PUT', input(node, { ca: young.cert, fingerprint: pin }));
    const answer = await call('/proxmox/sync', 'POST', {});
    if (vmids.length) assert.equal(answer.status, 200); else assert.deepEqual([answer.status, answer.body.error.code], [502, 'proxmox_clock_wrong']);
    const said = (await call('/inventory')).body.proxmox;
    assert.deepEqual([said.state, said.errorCode, said.certificateFailure?.kind], ['error', 'proxmox_clock_wrong', 'clock']);
  }
  assert.deepEqual(node.sent(), [], 'the token was not sent');
});

// Chapter 2.1: one save, and nobody overwrites what somebody else just changed.
test('a save that stops in the middle leaves the whole old connection', async t => {
  const { node, store, call, connection } = await connected(t);
  await call('/proxmox/sync', 'POST', {});
  const before = ['proxmox', 'proxmox_sync', 'proxmox_token_status'].map(key => store.setting(key));
  for (const key of ['proxmox_sync', 'proxmox_token_status']) {
    store.db.exec(`CREATE TEMP TRIGGER stop_here BEFORE UPDATE ON settings WHEN NEW.key='${key}' BEGIN SELECT RAISE(ABORT,'stopped here'); END`);
    const answer = await call('/proxmox', 'PUT', input(node, { secret: 'another-fixture-only-secret' }));
    store.db.exec('DROP TRIGGER stop_here');
    assert.ok(answer.status >= 400, String(answer.status));
    assert.deepEqual(['proxmox', 'proxmox_sync', 'proxmox_token_status'].map(name => store.setting(name)), before, key);
    assert.equal(connection().secret, secret);
  }
});
test('saving over what another administrator just changed is refused', async t => {
  const { node, store, call, connection } = await connected(t, { vmids: [101] });
  const seen = (await call('/inventory')).body.proxmox.revision;
  assert.match(seen, /^[0-9a-f]{32}$/);
  const first = await call('/proxmox', 'PUT', input(node, { secret: 'first-fixture-only-secret', revision: seen }));
  assert.equal(first.status, 200); assert.notEqual(first.body.proxmox.revision, seen);
  const sealed = store.setting('proxmox');
  const second = await call('/proxmox', 'PUT', input(node, { secret: 'second-fixture-only-secret', revision: seen }));
  assert.deepEqual([second.status, second.body.error.code], [409, 'proxmox_connection_changed']);
  assert.equal(store.setting('proxmox'), sealed); assert.equal(connection().secret, 'first-fixture-only-secret');
  const now = await call('/proxmox', 'PUT', input(node, { secret: 'second-fixture-only-secret', revision: first.body.proxmox.revision }));
  assert.equal(now.status, 200); assert.equal(connection().secret, 'second-fixture-only-secret');
  for (const revision of ['', 7, 'x'.repeat(32), { a: 1 }]) assert.equal((await call('/proxmox', 'PUT', input(node, { revision }))).status, 400, JSON.stringify(revision));
});
test('two first connections at once: the later one is told, and a page from before this version saves as it did', async t => {
  const node = await proxmoxNode(t, material), { call, connection } = await adminServer(t);
  const empty = (await call('/inventory')).body.proxmox;
  assert.deepEqual([empty.configured, empty.revision], [false, null]);
  assert.equal((await call('/proxmox', 'PUT', input(node, { revision: null }))).status, 200);
  const late = await call('/proxmox', 'PUT', input(node, { secret: 'late-fixture-only-secret', revision: null }));
  assert.deepEqual([late.status, late.body.error.code], [409, 'proxmox_connection_changed']);
  // 1.2.135 sends no revision.
  assert.equal((await call('/proxmox', 'PUT', input(node, { secret: 'older-page-only-secret' }))).status, 200);
  assert.equal(connection().secret, 'older-page-only-secret');
});
test('the same connection saved again writes nothing', async t => {
  const { node, store, call } = await connected(t);
  await call('/proxmox/sync', 'POST', {});
  const before = ['proxmox', 'proxmox_sync'].map(key => store.setting(key));
  const answer = await call('/proxmox', 'PUT', input(node));
  assert.deepEqual([answer.status, answer.body.proxmox.state], [200, 'ok']);
  assert.deepEqual(['proxmox', 'proxmox_sync'].map(key => store.setting(key)), before, 'an open Console and a running power task are not cut');
});
