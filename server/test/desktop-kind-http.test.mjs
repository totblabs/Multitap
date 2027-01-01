// A desktop that changes its kind, over the real HTTP server and a real Host channel: the channel goes with the old id,
// the apps read the new one, and nothing this process remembers of the old one stays. Synthetic data only.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { addVmDesktop, joinDesktop } from '../src/desktop-kind.mjs';

const origin = 'https://desktop-kind.fixture.invalid', uuid = 'a1234567-89ab-4def-8123-0123456789ab';
async function fixture(t) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), sockets = [], vm = { node: 'pve-a', vmid: 300, name: 'ACCOUNTING', status: 'running' };
  const admin = store.addUser({ name: 'kind-admin', role: 'admin', passwordHash: 'fake-no-login' }); store.addUser({ name: 'kind-user', role: 'user', passwordHash: 'fake-no-login' });
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!kind', secret: 'fake-no-real-secret' }), admin); store.keepSetting('proxmox_initialized', '1');
  const proxmox = { machineIndex: async () => ({ machines: new Map([[uuid, [vm]]]), total: 1, unread: 0 }), machineIdentity: async () => ({ machineUuid: uuid, name: vm.name }), vmStatus: async () => ({ status: vm.status }) };
  const adminToken = newToken(), clientToken = newToken();
  store.createSession(store.findUser('kind-admin'), tokenHash(adminToken), Date.now(), 3600000, 'admin'); store.createSession(store.findUser('kind-user'), tokenHash(clientToken), Date.now(), 3600000, 'client');
  // While the local PC is registered Proxmox is not asked yet; `lookupOptions` only takes the pause between two reads away.
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, hostRequestOptions: { lookupOptions: { minIntervalMs: 0 } }, relayOptions: { authorizationMs: 60000, heartbeatMs: 60000 }, logger: { error() {} } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); const base = 'http://127.0.0.1:' + server.address().port;
  t.after(async () => { for (const ws of sockets) ws.terminate(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const call = async (path, data, { method = data ? 'POST' : 'GET', client = false, host = false } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Origin: origin, ...(data ? { 'Content-Type': 'application/json' } : {}), ...(client ? { Authorization: 'Bearer ' + clientToken } : host ? { 'X-Multitap-Host-Request-Code': 'v1' } : { Cookie: '__Secure-multitap-admin=' + adminToken, 'X-CSRF-Token': vault.csrf(adminToken) }) }, body: data ? JSON.stringify(data) : undefined });
    return { status: response.status, body: await response.json() };
  };
  const ask = async hostname => { const input = { requestKey: newToken(), hostname, machineUuid: uuid, version: '1.1.124' }, created = await call('/hosts/requests', input, { host: true }); assert.equal(created.status, 201, created.body.error?.code); return { id: created.body.requestId, key: input.requestKey }; };
  const credentials = async request => (await call('/hosts/requests/status', { requestId: request.id, requestKey: request.key }, { host: true })).body.credentials;
  const channel = async token => { const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + token, 'X-Multitap-Host-Protocol': 'capabilities-v1' } }); sockets.push(ws); ws.on('error', () => {}); await once(ws, 'open'); await new Promise(resolve => setImmediate(resolve)); return ws; };
  const first = await ask('WORK-PC'), pc = await call(`/admin/hosts/requests/${first.id}/approve-pc`, { name: '회계 PC', acknowledgeCode: true, acknowledgeUnlinked: true }); assert.equal(pc.status, 200, pc.body.error?.code);
  store.assign('kind-user', pc.body.desktopId, admin);
  return { store, vault, server, relay: server.relay, admin, call, ask, credentials, channel, id: pc.body.desktopId, token: (await credentials(first)).hostToken };
}
test('the approval is refused while somebody is on the desktop, and afterwards leaves nothing of the old id behind', async t => {
  const f = await fixture(t), ws = await f.channel(f.token), { relay } = f;
  relay.hostUpdate.outcomes.set(f.id, { status: 'failed', code: 'install_failed' }); relay.previews.entries.set(f.id, { image: Buffer.alloc(4), pending: null, askedAt: 0 });
  const before = (await f.call('/desktops', undefined, { client: true })).body.desktops[0]; assert.equal(before.id, f.id); assert.equal(Object.hasOwn(before, 'formerId'), false);
  const again = await f.ask('WORK-PC'), listed = (await f.call('/admin/hosts/requests')).body.requests.find(row => row.requestId === again.id);
  assert.deepEqual([listed.vmLookup.state, listed.sameMachine.desktopId, listed.sameMachine.online, listed.sameMachine.another], ['matched', f.id, true, false]);
  const approve = () => f.call(`/admin/hosts/requests/${again.id}/approve`, { node: 'pve-a', vmid: 300, serverMatch: true, acknowledgeCode: true, replaceExisting: true, sameDesktopId: f.id });
  relay.sessions.set('held', { id: 'held', desktopId: f.id, mode: 'stream', ws: null });
  const busy = await approve(); assert.deepEqual([busy.status, busy.body.error.code], [409, 'host_registration_busy']); assert.equal(f.store.desktopName(f.id), '회계 PC');
  relay.sessions.delete('held');
  const closed = once(ws, 'close', { signal: AbortSignal.timeout(15000) }), approved = await approve(); assert.equal(approved.status, 200, approved.body.error?.code); assert.equal(approved.body.desktopId, 'pve-300'); await closed;
  assert.equal(relay.hosts.has(f.id), false); assert.equal(relay.hostUpdate.outcomes.has(f.id), false); assert.equal(relay.previews.entries.has(f.id), false);
  const { desktops } = (await f.call('/desktops', undefined, { client: true })).body; assert.deepEqual(desktops.map(row => [row.id, row.kind, row.name, row.formerId]), [['pve-300', 'vm', '회계 PC', f.id]]);
  await f.channel((await f.credentials(again)).hostToken); assert.equal(relay.hostConnected('pve-300'), true);
  // What a dropped channel leaves in the VM states must not come back as "silent since" of a desktop that is gone.
  assert.deepEqual(JSON.parse(f.store.setting('vm_away') ?? '{}'), {});
});
test('a second Windows with the same UUID is another PC while the first one is connected', async t => {
  const f = await fixture(t); await f.channel(f.token);
  const other = await f.ask('WAREHOUSE'), listed = (await f.call('/admin/hosts/requests')).body.requests.find(row => row.requestId === other.id);
  assert.equal(listed.sameMachine.another, true);
  const answer = await f.call(`/admin/hosts/requests/${other.id}/approve`, { node: 'pve-a', vmid: 300, serverMatch: true, acknowledgeCode: true, replaceExisting: true, sameDesktopId: f.id });
  assert.deepEqual([answer.status, answer.body.error.code], [409, 'local_pc_uuid_shared']); assert.equal(f.relay.hostConnected(f.id), true);
});
test('a Host whose desktop got a new id comes in anew as that desktop, with the token it has, and is told which one it is', async t => {
  const told = async ws => { const answer = once(ws, 'message', { signal: AbortSignal.timeout(15000) }); ws.send(JSON.stringify({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: false, virtualDisplayReady: false, monitors: [], diagnosticsSupported: true } })); return JSON.parse((await answer)[0]); };
  const f = await fixture(t), ws = await f.channel(f.token); assert.equal((await told(ws)).desktopId, f.id);
  const closed = once(ws, 'close', { signal: AbortSignal.timeout(15000) });
  const id = f.store.transaction(() => { const to = addVmDesktop(f.store, { name: 'X', vmid: 300, node: 'pve-a', now: Date.now() }); joinDesktop(f, f.id, to, { take: true, actor: f.admin, now: Date.now() }); return to; });
  f.relay.revalidate(); await closed; assert.equal(f.relay.hosts.size, 0);
  const again = await f.channel(f.token); assert.deepEqual([...f.relay.hosts.keys()], [id]); assert.equal((await told(again)).desktopId, id);
});
