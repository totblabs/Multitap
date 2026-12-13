import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomUUID } from 'node:crypto';
import { once } from 'node:events';
import { setImmediate as nextTurn } from 'node:timers/promises';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword, newToken, tokenHash } from '../src/security.mjs';

// relay.revalidate() walks every live channel. Only a successful request that
// can change state asks for it (once per event-loop turn), never a flood of
// unauthenticated misses, refusals or reads.
test('50 unauthenticated 404s, refused requests and reads trigger no revalidate; a successful change triggers one', async t => {
  const store = new Store(':memory:'), origin = 'https://revalidate.fixture.invalid', password = 'Revalidate-fixture-password-61!';
  store.addUser({ name: 'fixture-user', passwordHash: await hashPassword(password) });
  // The relay's own periodic check is pushed out of the way; only requests count here.
  const server = await buildServer({ store, publicOrigin: origin, relayOptions: { authorizationMs: 3600000 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  let runs = 0; const original = server.relay.revalidate.bind(server.relay);
  server.relay.revalidate = () => { runs++; return original(); };
  const base = `http://127.0.0.1:${server.address().port}`, settle = () => new Promise(resolve => setImmediate(resolve));
  const misses = await Promise.all(Array.from({ length: 50 }, (_, i) => fetch(base + '/no-such-page-' + i)));
  assert.deepEqual([...new Set(misses.map(response => response.status))], [404]);
  await Promise.all(misses.map(response => response.arrayBuffer()));
  const refused = await Promise.all([...Array.from({ length: 10 }, (_, i) => fetch(base + '/api/v1/no-such-route-' + i)),
    ...Array.from({ length: 5 }, () => fetch(base + '/api/v1/auth/login', { method: 'POST', headers: { Origin: origin, 'Content-Type': 'application/json' }, body: JSON.stringify({ username: 'fixture-user', password: 'wrong-password-only' }) }))]);
  assert.ok(refused.every(response => response.status >= 400)); await Promise.all(refused.map(response => response.arrayBuffer()));
  const health = await fetch(base + '/healthz'); assert.equal(health.status, 200); await health.arrayBuffer();
  await settle();
  assert.equal(runs, 0, 'nothing that failed or only read asked for a re-check');
  const login = await fetch(base + '/api/v1/auth/login', { method: 'POST', headers: { Origin: origin, 'Content-Type': 'application/json' }, body: JSON.stringify({ username: 'fixture-user', password }) });
  assert.equal(login.status, 200, JSON.stringify(await login.clone().json())); await login.arrayBuffer(); await settle();
  assert.equal(runs, 1, 'a successful sign-in re-checks once');
});

test('logout immediately retires concurrent unattached grants, busy connects and reads request no sweep', { timeout: 15000 }, async t => {
  const store = new Store(':memory:'), origin = 'https://grants.fixture.invalid';
  const desktops = [101, 102, 103, 104].map(vmid => ({
    vmid, node: 'fixture', name: 'VM ' + vmid, status: 'running', machineUuid: randomUUID()
  }));
  store.syncProxmox(desktops, 'fixture');
  function seed(name) {
    const token = newToken();
    store.addUser({ name, passwordHash: tokenHash(newToken()) });
    assert.equal(store.createSession(store.findUser(name), tokenHash(token), Date.now(), 3600000), true);
    return token;
  }
  const owner = seed('owner'), other = seed('other');
  const server = await buildServer({ store, proxmox: {}, publicOrigin: origin,
    relayOptions: { authorizationMs: 3600000 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const address = '127.0.0.1:' + server.address().port, base = 'http://' + address + '/api/v1';
  const hostStarts = [];
  await Promise.all(desktops.map(async ({ vmid, machineUuid }) => {
    const id = 'pve-' + vmid, enrollment = tokenHash(newToken()), host = newToken();
    store.assign(vmid === 104 ? 'other' : 'owner', id);
    store.issueEnrollment(id, machineUuid, enrollment, 'fixture');
    store.consumeEnrollment(enrollment, machineUuid, { hostname: 'TestHost', version: '1.0.0', tokenHash: tokenHash(host) });
    const ws = new WebSocket('ws://' + address + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + host } });
    ws.on('message', data => { if (JSON.parse(data).type === 'session.start') hostStarts.push(vmid); });
    await once(ws, 'open');
    ws.send(JSON.stringify({ type: 'host.capabilities', capabilities: {
      service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true
    } }));
    const [data] = await once(ws, 'message');
    assert.equal(JSON.parse(data).accepted, true);
  }));

  async function request(path, status, token = owner, data) {
    const response = await fetch(base + path, { method: data ? 'POST' : 'GET',
      headers: { Origin: origin, Authorization: 'Bearer ' + token, 'Content-Type': 'application/json' },
      body: data && JSON.stringify(data) });
    assert.equal(response.status, status);
    return response.json();
  }
  const connect = (vmid, status = 200, token = owner) =>
    request('/desktops/pve-' + vmid + '/connect', status, token, { mode: 'stream' });
  const relay = server.relay, revalidate = relay.revalidate.bind(relay);
  let checks = 0;
  relay.revalidate = () => { checks++; return revalidate(); };
  const kept = await connect(104, 200, other);
  await nextTurn();
  const before = checks;
  assert.ok(before > 0);
  await Promise.all([connect(104, 409, other), request('/auth/me', 200, other)]);
  await nextTurn();
  assert.equal(checks, before, 'failed grants and reads scheduled a check');

  // Real sockets may span multiple turns. Check the reservation boundary,
  // not how the kernel grouped the requests.
  const grants = await Promise.all([101, 102, 103].map(id => connect(id)));
  assert.equal(relay.sessions.size, 4);
  for (const { sessionId } of grants) assert.ok(relay.sessions.has(sessionId));
  await request('/auth/logout', 200, owner, {});
  assert.equal(relay.sessions.size, 1, 'logout left an unattached reservation alive');
  assert.ok(relay.sessions.has(kept.sessionId));
  for (const { sessionId } of grants) {
    const ws = new WebSocket('ws://' + address + '/api/v1/sessions/' + sessionId, { headers: { Authorization: 'Bearer ' + owner } });
    const status = await new Promise((resolve, reject) => {
      ws.once('error', reject);
      ws.once('open', () => { ws.terminate(); resolve(101); });
      ws.once('unexpected-response', (_, response) => { response.resume(); resolve(response.statusCode); });
    });
    assert.equal(status, 401);
  }
  assert.deepEqual(hostStarts, []);
});
