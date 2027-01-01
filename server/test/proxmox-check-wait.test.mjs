// A check of a Proxmox also says which local PCs are its VMs (docs/design-multi-proxmox.md 6.1). That look must not cost the
// administrator the result of the check: the listener ends a request that is silent for 20 s, and a check of a Proxmox that
// does not answer has used up its time already. Nor does a check of one Proxmox wait for another.
import test from 'node:test';
import assert from 'node:assert/strict';
import { several } from './fixtures/connections-admin.mjs';
import { localPc } from './helpers/machines.mjs';

const readMs = 3000;
const withPc = f => localPc({ ...f, admin: f.store.findUser('admin').id, user: f.store.findUser('alice').id }, { name: 'PC', fetched: true });
const hang = fake => { fake.answer = async seen => seen.path.startsWith('/nodes/pve/') ? new Promise(() => {}) : false; };
const timed = async work => { const at = performance.now(), answer = await work(); return { answer, ms: performance.now() - at }; };

for (const kind of ['silent', 'node']) test(`a check with a local PC of a Proxmox that does not answer (${kind}) ends in the time of the check`, async t => {
  const f = await several(t, { count: 1, vmids: [100, 101, 102, 103, 104, 105, 106, 107, 108], proxmoxReadMs: readMs });
  withPc(f); if (kind === 'silent') await f.fakes[0].set('silent'); else hang(f.fakes[0]);
  const { answer, ms } = await timed(() => f.call('/proxmox/sync', 'POST', {}));
  await f.fakes[0].set('ok'); f.fakes[0].answer = null;
  assert.equal(answer.status, 200, JSON.stringify(answer.body)); assert.equal(answer.body.unavailable, 9);
  assert.ok(ms < readMs + 900, `${Math.round(ms)} ms of ${readMs}`);
});
test('a check with a local PC of one Proxmox does not wait for another that hangs, and still finds its own', async t => {
  const f = await several(t, { count: 2, vmids: [100, 101], proxmoxReadMs: readMs }); withPc(f); hang(f.fakes[1]);
  const { answer, ms } = await timed(() => f.call('/proxmox/connections/1/sync', 'POST', {}));
  f.fakes[1].answer = null;
  assert.equal(answer.status, 200, JSON.stringify(answer.body)); assert.deepEqual(answer.body.localPcs, []);
  assert.ok(ms < 1500, `${Math.round(ms)} ms`);
});
