// A disabled account (계정 중지): its person typed the right password and heard that it was wrong, and so did the
// administrator who read the records. Whoever does not know the password still hears nothing about the account.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { createServer, request } from 'node:http';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { normalizeServerAccess } from '../update/server-access-policy.mjs';

const origin = 'https://disabled-account-tests.example';
const password = 'Disabled-account-tests-71!', wrong = 'Not-the-password-71!', own = 'Picked-by-owner-71!';

async function setup(t) {
  const store = new Store(':memory:'), hash = await hashPassword(password);
  store.addUser({ name: 'admin', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'second', passwordHash: hash, role: 'admin' });
  store.addUser({ name: 'alice', passwordHash: hash });
  // The Console page answers over HTTPS only: behind a proxy, as in browser-console-http.test.mjs.
  const reservation = createServer(); await new Promise(resolve => reservation.listen(0, '127.0.0.1', resolve));
  const port = reservation.address().port; await new Promise(resolve => reservation.close(resolve));
  const access = normalizeServerAccess({ protocol: 'server-access-v1', primaryOrigin: origin, trustedProxies: ['127.0.0.1'],
    https: { enabled: true, origin, mode: 'proxy', listenHost: '127.0.0.1', listenPort: port }, http: { enabled: false, origin: null, listenHost: '127.0.0.1', listenPort: port } });
  const server = await buildServer({ store, vault: new Vault(randomBytes(32)), publicOrigin: origin, accessConfig: access, trustedProxies: access.trustedProxies, loginLimit: 40, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(port, '127.0.0.1', resolve));
  t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const post = (path, data) => new Promise((resolve, reject) => {
    const bytes = Buffer.from(JSON.stringify(data));
    const req = request({ hostname: '127.0.0.1', port, path, method: 'POST', headers: { Host: new URL(origin).host, 'X-Forwarded-Proto': 'https', Origin: origin, 'Content-Type': 'application/json', 'Content-Length': bytes.length } }, res => {
      const chunks = []; res.on('data', value => chunks.push(value)); res.on('end', () => resolve({ status: res.statusCode, error: JSON.parse(Buffer.concat(chunks)).error }));
    });
    req.on('error', reject); req.end(bytes);
  });
  const ways = {
    'the apps': (username, secret) => post('/api/v1/auth/login', { username, password: secret }),
    'the Console page': (username, secret) => post('/console/api/login', { username, password: secret }),
    'the admin page': (username, secret) => post('/api/v1/admin/login', { username, password: secret }),
    'the first password': (username, secret) => post('/api/v1/auth/password/initial', { username, password: secret, newPassword: own, passwordConfirmation: own }),
  };
  const failures = () => store.db.prepare("SELECT actor,subject FROM audit_events WHERE event='login_failed' ORDER BY id").all().map(row => [row.actor, row.subject]);
  return { store, ways, failures };
}

test('a disabled account hears that it is disabled on every way in, after the right password only', async t => {
  const f = await setup(t), refused = { code: 'invalid_credentials', message: 'invalid_credentials' };
  for (const name of ['alice', 'second']) f.store.setUserEnabled(name, false);
  for (const [way, signIn] of Object.entries(f.ways)) for (const name of ['alice', 'second']) {
    // The code stays the one every released app has a sentence for; the reason beside it is what a new one reads.
    assert.deepEqual(await signIn(name, password), { status: 401, error: { ...refused, details: { reason: 'account_disabled' } } }, `${name}, ${way}`);
    assert.deepEqual(await signIn(name, wrong), { status: 401, error: refused }, `${name}, ${way}: a wrong password is wrong`);
    assert.deepEqual(await signIn('nobody', password), { status: 401, error: refused }, `${way}: an account that does not exist`);
  }
  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM sessions').get().n, 0);
  assert.equal(f.store.db.prepare('SELECT count(*) AS n FROM users WHERE password_hash=?').get(f.store.findUser('admin').password_hash).n, 3, 'no password was changed');
  f.store.setUserEnabled('alice', true);
  assert.equal((await f.ways['the apps']('alice', password)).status, 200);
});

test('the record of a failed sign-in keeps the reason', async t => {
  const f = await setup(t);
  await f.ways['the apps']('alice', wrong); await f.ways['the apps']('nobody', password);
  // The right password of an account that is no administrator, on the admin page.
  assert.deepEqual(await f.ways['the admin page']('alice', password), { status: 401, error: { code: 'invalid_credentials', message: 'invalid_credentials' } });
  f.store.setUserEnabled('alice', false);
  for (const signIn of Object.values(f.ways)) await signIn('alice', password);
  await f.ways['the first password']('alice', wrong);
  assert.deepEqual(f.failures(), [['alice', ''], ['nobody', ''], ['alice', 'administrator_required'], ...Array(4).fill(['alice', 'account_disabled']), ['alice', '']]);
});
