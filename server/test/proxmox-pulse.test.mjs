// proxmox-pulse-v1: a connection none of whose VMs is registered says how it is now, not how the last check found it
// (docs/design-multi-proxmox.md chapter 17). Against fake Proxmox servers over real TLS.
import test from 'node:test';
import assert from 'node:assert/strict';
import { pasted, several } from './fixtures/connections-admin.mjs';
import { PowerControl } from '../src/power.mjs';

const gone = ({ before }) => before > 0, once = ({ code, before }) => !!code && before === null;
// The power control of the server under test.
function controlOf(t, seen) { const { refreshConnection } = PowerControl.prototype; t.mock.method(PowerControl.prototype, 'refreshConnection', function (...args) { seen(this); return refreshConnection.apply(this, args); }); }
// Two Proxmox; nothing of the second is registered. looked: what the page that stays open reads; heard: looks until the answers of the
// second are as they should be.
async function world(t, pulseMs = 0, options = {}) {
  let power = null; controlOf(t, control => { power = control; });
  const w = await several(t, { connected: 1, powerOptions: { pulseMs, cacheMs: 0 }, ...options }), { call, fakes: [, second] } = w;
  const added = await call('/proxmox/connections', 'POST', pasted(second, { name: '지점', firstName: '본사' })); assert.equal(added.status, 201, JSON.stringify(added.body));
  const looked = async () => (await call('/resources')).body.proxmoxConditions.find(row => row.connection === 2);
  await looked();
  const heard = async right => { for (const limit = performance.now() + 15000; !right(power.pulseOf(2) ?? {});) { assert.ok(performance.now() < limit, 'it never came: ' + right); await looked(); await new Promise(resolve => setTimeout(resolve, 5)); } return looked(); };
  return { ...w, second, power, looked, heard };
}
test('a Proxmox without a registered desktop that stopped is told as that, and back again when it answers', async t => {
  const w = await world(t), before = await w.looked(); assert.deepEqual([before.state, before.errorCode, before.attemptedAt], ['ok', null, null]);
  await w.second.set('refused'); const away = await w.heard(gone); assert.deepEqual([away.state, away.errorCode, away.checkedAt], ['error', 'proxmox_unreachable', before.checkedAt]); assert.ok(away.attemptedAt > before.checkedAt);
  // The same on its own page, and the one that answers is not touched by it.
  assert.deepEqual((await w.list()).map(row => [row.connection, row.state, row.desktopCount]), [[1, 'ok', 2], [2, 'error', 0]]);
  await w.second.set('ok'); const back = await w.heard(({ code }) => code === null); assert.deepEqual([back.state, back.errorCode], ['ok', null]);
  assert.deepEqual(w.errors, []);
});
test('one answer that did not come says nothing yet', async t => {
  const w = await world(t, 60000); await w.heard(({ code }) => code === null); await w.second.set('broken'); w.power.reading(2).pulsedAt = null;
  assert.equal((await w.heard(once)).state, 'ok');
});
test('why it does not answer is told: a token that is not taken any more, another certificate', async t => {
  for (const [mode, code] of [['denied', 'proxmox_permission_denied'], ['certificate', 'proxmox_certificate_error']]) {
    const w = await world(t); await w.second.set(mode); assert.equal((await w.heard(gone)).errorCode, code); w.second.allowStrangers = true;
  }
});
test('a check that failed is over when Proxmox answers again, unless it was about what the token may see', async t => {
  const w = await world(t), sync = () => w.call('/proxmox/connections/2/sync', 'POST', {});
  await w.second.set('refused'); assert.equal((await sync()).body.error.code, 'proxmox_unreachable'); assert.equal((await w.looked()).state, 'error');
  const then = Date.now();
  await w.second.set('ok'); const back = await w.heard(({ at, code }) => at > then && code === null); assert.deepEqual([back.state, back.errorCode], ['ok', null]);
  const rights = w.second.rights; w.second.rights = {}; assert.equal((await sync()).body.error.code, 'proxmox_audit_missing'); const since = Date.now();
  assert.equal((await w.heard(({ at }) => at > since)).errorCode, 'proxmox_audit_missing'); w.second.rights = rights;
});
test('nobody waits for it, it is asked no more often than pulseMs, and one with desktops is not asked', async t => {
  const w = await world(t, 60000); await w.heard(({ code }) => code === null); await w.second.set('silent'); w.power.pulseMs = 0; w.second.forget();
  const began = performance.now(); for (let n = 0; n < 5; n++) await w.looked();
  assert.ok(performance.now() - began < 2000, 'a page waited for a Proxmox that says nothing');
  assert.equal(w.second.asked().length, 1, 'one question at a time'); w.power.pulseMs = 60000; await w.second.set('ok'); await w.heard(once);
  w.second.forget(); for (let n = 0; n < 5; n++) await w.looked(); assert.equal(w.second.asked().length, 0);
  assert.equal(w.power.pulseOf(1), null); assert.equal(w.fakes[0].requests.some(seen => seen.path?.endsWith('/version')), false);
});
test('a check that went well stands after what was heard before it: again one question without an answer says nothing', async t => {
  const w = await world(t); await w.second.set('refused'); assert.equal((await w.heard(gone)).state, 'error'); w.power.pulseMs = 60000;
  await w.second.set('ok'); assert.equal((await w.call('/proxmox/connections/2/sync', 'POST', {})).status, 200); assert.equal((await w.looked()).state, 'ok'); const then = Date.now();
  await w.second.set('refused'); w.power.reading(2).pulsedAt = null; assert.equal((await w.heard(({ at }) => at > then)).state, 'ok');
  w.power.pulseMs = 0; assert.equal((await w.heard(({ before }) => before > then)).state, 'error');
});
test('what was heard with other settings says nothing about the new ones', async t => {
  const w = await world(t); await w.second.set('refused'); assert.equal((await w.heard(gone)).state, 'error');
  w.power.forgetConnection(2); assert.equal(w.power.pulseOf(2), null);
});
test('a Proxmox that is away goes on being away when its last desktop leaves it', async t => {
  let power = null; controlOf(t, control => { power = control; });
  const w = await several(t, { vmids: [100], powerOptions: { pulseMs: 0, askMs: 0, cacheMs: 0 } }), [, second] = w.fakes, said = [];
  // (The page alone reads the VMs every ten seconds.)
  const looked = async () => { await power?.refresh({ maxAgeMs: 0 }); const row = (await w.call('/resources')).body.proxmoxConditions.find(row => row.connection === 2); said.push(row.state); return row; };
  const until = async state => { for (const limit = performance.now() + 15000; (await looked()).state !== state;) assert.ok(performance.now() < limit, 'never ' + state); };
  await until('ok'); await second.set('refused'); await until('error');
  const [id] = w.store.registeredVmTargets(2).map(row => row.desktopId), host = w.store.db.prepare('SELECT id FROM hosts WHERE desktop_id=?').get(id).id;
  const gone = await w.call('/desktops/' + id + '/host', 'DELETE', { expectedHostId: host, confirm: true }); assert.equal(gone.status, 200, JSON.stringify(gone.body)); assert.equal(w.store.registeredVmTargets(2).length, 0);
  said.length = 0; for (let n = 0; n < 25; n++) { await looked(); await new Promise(resolve => setTimeout(resolve, 5)); }
  assert.deepEqual([...new Set(said)], ['error']); assert.equal((await w.entry(2)).errorCode, 'proxmox_unreachable');
  await second.set('ok'); await until('ok'); await second.set('refused'); await until('error');
});
test('a single question without an answer is forgotten when nobody looked for a while, and what was known to be away is not', async t => {
  let later = 0; const w = await world(t, 60000, { powerOptions: { pulseMs: 60000, cacheMs: 0, now: () => Date.now() + later } }), next = async hours => { const { at } = w.power.pulseOf(2); later += hours * 3600000; w.power.reading(2).pulsedAt = null; return w.heard(pulse => pulse.at > at); };
  await w.heard(({ code }) => code === null); await w.second.set('refused');
  assert.equal((await next(0)).state, 'ok'); assert.equal((await next(5)).state, 'ok', 'hours after the last one it is the first again');
  assert.equal((await next(0)).state, 'error'); assert.equal((await next(5)).state, 'error');
});
