// The clock of sign-ins (src/session-access.mjs forwardClock) over the real HTTP server. The server's clock was hours
// ahead for a moment, as one whose hardware clock keeps the local time is until time synchronisation, and is right again.
// Virtual time: `wall` is that clock, `passed` the time that really passes. Loopback, memory SQLite, synthetic accounts.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer, request } from 'node:http';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { usageLive } from '../src/usage.mjs';
import { hashPassword, tokenHash } from '../src/security.mjs';
import { normalizeServerAccess } from '../update/server-access-policy.mjs';

const origin = 'https://sign-in-clock.fixture.invalid', password = 'Only-a-synthetic-clock-fixture-42!';
const minute = 60000, hour = 60 * minute;
let passwordHash;
const listen = (server, port) => new Promise(resolve => server.listen(port, '127.0.0.1', resolve));
async function fixture(t) {
  passwordHash ??= await hashPassword(password);
  const store = new Store(':memory:'), vault = new Vault(Buffer.alloc(32, 23)), time = { wall: Date.now(), passed: 0 };
  for (const [name, role] of [['boss', 'admin'], ['alice', 'user'], ['bobby', 'user']]) store.addUser({ name, passwordHash, role });
  const reserved = createServer(); await listen(reserved, 0);
  const { port } = reserved.address(); await new Promise(resolve => reserved.close(resolve));
  const accessConfig = normalizeServerAccess({ protocol: 'server-access-v1', primaryOrigin: origin, https: { enabled: true, origin, mode: 'proxy', listenHost: '127.0.0.1', listenPort: port },
    http: { enabled: false, origin: null, listenHost: '127.0.0.1', listenPort: port }, trustedProxies: ['127.0.0.1'] });
  let server;
  const start = async () => {
    server = await buildServer({ store, vault, publicOrigin: origin, accessConfig, trustedProxies: accessConfig.trustedProxies, loginLimit: 1000, addressLimit: 1000,
      initialSetupOptions: { announce: () => {} }, sessionAccessOptions: { now: () => time.wall, monotonic: () => time.passed },
      relayOptions: { authorizationMs: 3600000, heartbeatMs: 3600000 }, logger: { error: value => assert.fail(JSON.stringify(value)) } });
    await listen(server, port);
  };
  const stop = async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); };
  await start(); t.after(async () => { await stop(); store.close(); });
  const call = (path, { method = 'GET', data, token, cookie, intent } = {}) => new Promise((resolve, reject) => {
    const bytes = data === undefined ? null : Buffer.from(JSON.stringify(data));
    const sent = request({ hostname: '127.0.0.1', port, path, method: data === undefined ? method : 'POST', headers: { Host: new URL(origin).host, 'X-Forwarded-Proto': 'https', Origin: origin,
      ...(bytes ? { 'Content-Type': 'application/json', 'Content-Length': bytes.length } : {}), ...(token ? { Authorization: 'Bearer ' + token } : {}), ...(cookie ? { Cookie: cookie } : {}),
      ...(intent ? { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': intent } : {}) } }, res => {
      const chunks = []; res.on('data', chunk => chunks.push(chunk)); res.on('end', () => { const text = Buffer.concat(chunks).toString(); resolve({ status: res.statusCode, headers: res.headers, body: text ? JSON.parse(text) : null }); });
    });
    sent.on('error', reject); sent.end(bytes);
  });
  const signIn = username => call('/api/v1/auth/login', { data: { username, password }, intent: 'confirmable-v1' });
  const state = async token => { const { status, body } = await call('/api/v1/auth/me', { token }); return status === 200 ? 'signed in' : body.error.code; };
  const type = async token => assert.equal((await call('/api/v1/auth/activity', { data: {}, token })).status, 200);
  const pass = ms => { time.wall += ms; time.passed += ms; };
  return { store, time, pass, call, signIn, state, type, restart: async () => { await stop(); time.passed = 0; await start(); },
    // Somebody uses it all the time, so that only the eight hours can end it.
    work: async (token, ms) => { for (let done = 0; done < ms; done += 20 * minute) { await type(token); pass(Math.min(20 * minute, ms - done)); } },
    // Seen by the look for idle sign-ins, which comes every second.
    ahead: ms => { time.wall += ms; server.sessionAccess.sweepIdle(); time.wall -= ms; }, relay: () => server.relay };
}
async function until(predicate) { for (let i = 0; i < 60; ++i) { if (predicate()) return; await new Promise(resolve => setTimeout(resolve, 50)); } assert.fail('bounded fixture wait'); }

test('after a server clock that was hours ahead, a sign-in nobody uses still ends after half an hour', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const { status, body } = await f.signIn('alice'); assert.equal(status, 200);
  // What the app is told is right by its own clock too.
  assert.equal(body.expiresInMs, 8 * hour); assert.equal(Date.parse(body.expiresAt), f.time.wall + 8 * hour);
  f.pass(30 * minute - 1); assert.equal(await f.state(body.sessionToken), 'signed in');
  f.pass(1); assert.equal(await f.state(body.sessionToken), 'session_idle_timeout');
});

test('after a server clock that was hours ahead, a sign-in lasts eight hours from its last renewal, in the app and in the browser Console', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const unrenewed = (await f.signIn('alice')).body.sessionToken; await f.work(unrenewed, 8 * hour - 1);
  assert.equal(await f.state(unrenewed), 'signed in'); f.pass(1); assert.equal(await f.state(unrenewed), 'session_expired');

  const app = (await f.signIn('alice')).body.sessionToken; await f.work(app, 7 * hour);
  const renewed = (await f.call('/api/v1/auth/renew', { method: 'POST', token: app })).body;
  assert.equal(renewed.expiresInMs, 8 * hour); assert.equal(Date.parse(renewed.expiresAt), f.time.wall + 8 * hour);
  assert.equal(Date.parse((await f.call('/api/v1/auth/me', { token: app })).body.expiresAt), f.time.wall + 8 * hour);
  await f.work(app, 8 * hour - 1); assert.equal(await f.state(app), 'signed in');
  f.pass(1); assert.equal(await f.state(app), 'session_expired');

  const cookie = (await f.call('/console/api/login', { data: { username: 'bobby', password } })).headers['set-cookie'][0].split(';')[0], browser = cookie.split('=')[1];
  await f.work(browser, 7 * hour); assert.equal((await f.call('/console/api/session', { cookie })).status, 200);
  await f.work(browser, 8 * hour - 1); assert.equal(await f.state(browser), 'signed in');
  f.pass(1); assert.equal(await f.state(browser), 'session_expired');
});

test('after a server clock that was hours ahead, questions about another sign-in that nobody answers do not add up', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const { sessionToken } = (await f.signIn('alice')).body;
  for (let i = 0; i < 6; i++) { await f.type(sessionToken); f.pass(4 * minute); assert.equal((await f.signIn('alice')).body.error.code, 'login_confirmation_required', 'question ' + (i + 1)); }
});

test('a restart keeps the sign-ins although the server clock is behind the times stored with them, and they end when they should', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const alice = (await f.signIn('alice')).body.sessionToken; f.pass(10 * minute); await f.type(alice);
  await f.restart(); assert.equal(await f.state(alice), 'signed in');
  f.pass(30 * minute - 1); assert.equal(await f.state(alice), 'signed in');
  f.pass(1); assert.equal(await f.state(alice), 'session_idle_timeout');
  // A machine that starts with a clock of years ago, until time synchronisation sets it right a moment later.
  const bobby = (await f.signIn('bobby')).body.sessionToken, years = 20 * 365 * 24 * hour;
  f.time.wall -= years; await f.restart(); assert.equal(await f.state(bobby), 'signed in');
  f.pass(5000); f.time.wall += years; assert.equal(await f.state(bobby), 'signed in');
});

test('the sign-in records have the real times although the server clock had been hours ahead, and nobody is shown after the end', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const { sessionToken } = (await f.signIn('alice')).body, at = f.time.wall, iso = new Date(at).toISOString();
  const record = () => ({ ...f.store.db.prepare('SELECT started_at,end_reason FROM usage_logins').get() });
  const audit = event => f.store.db.prepare('SELECT created_at FROM audit_events WHERE event=?').get(event)?.created_at;
  assert.deepEqual(record(), { started_at: at, end_reason: null }); assert.equal(audit('login_succeeded'), at);
  assert.deepEqual(usageLive(f.store, f.relay(), at).logins.map(row => [row.account, row.since]), [['alice', iso]]);
  await f.work(sessionToken, 8 * hour); await until(() => record().end_reason);
  assert.equal(record().end_reason, 'expired'); assert.deepEqual(usageLive(f.store, f.relay(), f.time.wall).logins, []);
  await f.signIn('bobby'); f.pass(30 * minute); await until(() => audit('client_idle_logout'));
  assert.equal(audit('client_idle_logout'), f.time.wall);
});

test('an administrator page stays open when its account signs in with the app after a server clock that was hours ahead', async t => {
  const f = await fixture(t); f.ahead(9 * hour);
  const cookie = (await f.call('/api/v1/admin/login', { data: { username: 'boss', password } })).headers['set-cookie'][0].split(';')[0];
  const { status, body } = await f.signIn('boss'); assert.equal(status, 200); assert.equal(await f.state(body.sessionToken), 'signed in');
  assert.equal((await f.call('/api/v1/admin/session', { cookie })).status, 200);
});
