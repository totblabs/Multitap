import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomBytes } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { totpAt } from '../src/mfa-primitives.mjs';
import { fixture as twoStep, password as twoStepPassword } from './helpers/mfa-management-fixture.mjs';

// update-sign-in-v1 (session-access.mjs, http.mjs): Android replaces an app without a word to it, so the sign-in of the old
// version is still open when the new one starts. A one-time code, taken for that sign-in just before, lets the app that comes
// back end exactly that one, unasked. Everything else is as without a code.
const origin = 'https://update-sign-in.fixture.invalid', password = 'Only-a-synthetic-update-fixture-8!';
const minute = 60000, hour = 60 * minute, life = 15 * minute;
const askedFor = 'session_reauthentication_required', taken = 'pc_login_requires_interaction';
let passwordHash;
async function fixture(t, policy = {}) {
  passwordHash ??= await hashPassword(password);
  const store = new Store(':memory:'); let clock = Date.now(), mono = 1000, server, base;
  const owner = store.addUser({ name: 'owner', passwordHash, role: 'admin' });
  for (const name of ['alice', 'bobby']) store.addUser({ name, passwordHash });
  store.saveSetting('proxmox_initialized', '1', owner);
  async function start() {
    server = await buildServer({ store, vault: new Vault(Buffer.alloc(32, 29)), publicOrigin: origin, loginLimit: 60, addressLimit: 90,
      sessionAccessOptions: { now: () => clock, monotonic: () => mono, policy }, logger: { error: error => assert.fail(error) } });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); base = 'http://127.0.0.1:' + server.address().port;
  }
  const stop = async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); };
  await start(); t.after(async () => { await stop(); store.close(); });
  const call = async (path, { data, token, intent, code } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method: data === undefined ? 'GET' : 'POST', headers: { Origin: origin,
      ...(data === undefined ? {} : { 'Content-Type': 'application/json' }), ...(token ? { Authorization: 'Bearer ' + token } : {}),
      ...(intent ? { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': intent } : {}),
      ...(code === undefined ? {} : { 'X-Multitap-Update-Code': code }) }, body: data === undefined ? undefined : JSON.stringify(data) });
    const body = await response.json(); return { status: response.status, code: body.error?.code ?? null, token: body.sessionToken, body };
  };
  return { store, call,
    async person(username = 'alice') {
      const answer = await call('/auth/login', { data: { username, password }, intent: 'confirmable-v1' }); if (answer.status === 200) return answer.token;
      assert.equal(answer.code, 'login_confirmation_required');
      const next = await call('/auth/login/confirm', { data: { challengeToken: answer.body.error.details.challengeToken, confirm: true }, intent: 'confirmable-v1' });
      assert.equal(next.status, 200); return next.token;
    },
    // Just before the app hands its update to Android.
    async code(token) {
      const answer = await call('/auth/update-code', { data: {}, token }); assert.equal(answer.status, 200, JSON.stringify(answer.body));
      const { code, ...rest } = answer.body; assert.deepEqual(rest, { protocol: 'update-sign-in-v1', expiresInMs: life }); assert.match(code, /^[A-Za-z0-9_-]{43}$/);
      return code;
    },
    // The first start of the updated app: by itself, with the remembered password.
    updated: (code, { username = 'alice', intent = 'recovery-v1', secret = password } = {}) => call('/auth/login', { data: { username, password: secret }, intent, code }),
    signOut: async token => assert.equal((await call('/auth/logout', { data: {}, token })).status, 200),
    // Why this sign-in is over; null while it is not.
    over: async token => (await call('/auth/me', { token })).code,
    ends: () => store.db.prepare('SELECT end_reason FROM usage_logins WHERE user_id=? ORDER BY id').all(store.findUser('alice').id).map(row => row.end_reason),
    events: () => store.db.prepare('SELECT event FROM audit_events WHERE actor=? ORDER BY id').all(store.findUser('alice').id).map(row => row.event),
    notices: () => store.db.prepare('SELECT count(*) n FROM session_end_reasons').get().n,
    advance: ms => { clock += ms; mono += ms; }, setClock: ms => { clock += ms; }, run: ms => { mono += ms; },
    restart: async () => { await stop(); await start(); } };
}

test('the first start after the app\'s own update goes on with the sign-in it left behind, and nothing calls that a sign-in elsewhere', async t => {
  const f = await fixture(t), before = await f.person();
  assert.equal((await f.updated()).code, taken, 'without a code the account is in use');
  const code = await f.code(before); assert.equal(await f.over(before), null, 'asking for one ends nothing'); assert.deepEqual(f.ends(), [null]);
  const back = await f.updated(code); assert.equal(back.status, 200, back.code);
  assert.equal(await f.over(back.token), null); assert.equal(await f.over(before), 'session_expired', 'as after a sign-out');
  assert.deepEqual(f.ends(), ['app_updated', null]); assert.equal(f.notices(), 0);
  assert.deepEqual(f.events(), ['login_succeeded', 'client_login_continued', 'login_succeeded']);
  // From here it is a sign-in like any other: signed out of by hand, and the app may come back by itself.
  await f.signOut(back.token); assert.equal((await f.updated()).status, 200); assert.deepEqual(f.ends(), ['app_updated', 'logout', null]);
});

test('a code counts once, for the sign-in it was given to, and only the newest: anything else is as without one', async t => {
  const f = await fixture(t), token = await f.person(), code = await f.code(token), foreign = await f.code(await f.person('bobby'));
  for (const other of [foreign, randomBytes(32).toString('base64url'), '', 'x', code.slice(1), `${code}, ${code}`]) {
    const answer = await f.updated(other); assert.equal(answer.status, 409); assert.equal(answer.code, taken, JSON.stringify(other));
  }
  assert.equal((await f.updated(code, { username: 'bobby' })).code, taken);
  // It signs nobody in, and a wrong password does not spend it.
  assert.equal((await f.updated(code, { secret: 'not the password' })).code, 'invalid_credentials');
  assert.equal(await f.over(token), null);
  const newest = await f.code(token); assert.equal((await f.updated(code)).code, taken);
  const back = await f.updated(newest); assert.equal(back.status, 200, back.code);
  assert.equal((await f.updated(newest)).code, taken); assert.equal(await f.over(back.token), null);
  assert.equal((await f.updated(foreign, { username: 'bobby' })).status, 200);
});

test('a code is good for fifteen minutes, by the server\'s clock and by the time it ran', async t => {
  const f = await fixture(t, { idleTimeoutMs: 24 * hour }); let code = await f.code(await f.person()); f.advance(life - 1);
  const back = await f.updated(code); assert.equal(back.status, 200, back.code);
  // As it should be; in a server that was paused and did not notice; and set back an hour, when the clock of the sign-ins stands still.
  for (const pass of [() => f.advance(life), () => f.setClock(life), () => { f.setClock(-hour); f.run(life); }]) {
    code = await f.code(back.token); pass(); assert.equal((await f.updated(code)).code, taken);
  }
  assert.equal(await f.over(back.token), null); assert.deepEqual(f.ends(), ['app_updated', null]);
});

test('the code of a sign-in that is over counts for nothing: left alone, taken over, signed out of', async t => {
  const f = await fixture(t, { idleTimeoutMs: 10 * minute, warningMs: minute });
  // Left alone while Android installed: nobody noticed yet, and then the server did.
  let token = await f.person(), code = await f.code(token); f.advance(10 * minute);
  assert.ok([taken, askedFor].includes((await f.updated(code)).code)); assert.equal(await f.over(token), 'session_idle_timeout');
  assert.equal((await f.updated(code)).code, askedFor);
  // The person went on at another PC meanwhile.
  token = await f.person(); code = await f.code(token); const pc = await f.person();
  assert.equal((await f.updated(code)).code, taken); assert.equal(await f.over(pc), null); assert.equal(await f.over(token), 'pc_login_replaced');
  code = await f.code(pc); await f.signOut(pc); assert.equal((await f.updated(code)).status, 200);
  assert.deepEqual(f.ends(), ['session_idle_timeout', 'pc_login_replaced', 'logout', null]); assert.ok(!f.events().includes('client_login_continued'));
});

test('a person at the sign-in screen is asked as ever, also by an app from before the policy headers, and that spends no code', async t => {
  const f = await fixture(t), token = await f.person(), code = await f.code(token);
  assert.equal((await f.updated(code, { intent: 'confirmable-v1' })).code, 'login_confirmation_required');
  assert.equal((await f.updated(code, { intent: 'interactive-v1' })).code, taken);
  assert.equal((await f.updated(code, { intent: null })).code, 'login_confirmation_required');
  assert.equal(await f.over(token), null); assert.equal((await f.updated(code)).status, 200);
});

test('a code never ends more than the one sign-in: with a second one open the account is in use', async t => {
  const f = await fixture(t), token = await f.person(), code = await f.code(token), row = f.store.db.prepare('SELECT * FROM sessions').get();
  f.store.db.prepare('INSERT INTO sessions(token_hash,user_id,created_at,expires_at,purpose,issuer) VALUES(?,?,?,?,?,?)').run('ab'.repeat(32), row.user_id, row.created_at, row.expires_at, 'client', 'legacy');
  assert.equal((await f.updated(code)).code, taken); assert.equal(await f.over(token), null);
  f.store.logout('ab'.repeat(32)); assert.equal((await f.updated(code)).status, 200);
});

test('a server that restarted meanwhile knows no code; the sign-in it kept goes on, and may ask for a new one', async t => {
  const f = await fixture(t), token = await f.person(), code = await f.code(token); await f.restart();
  assert.equal((await f.updated(code)).code, taken); assert.equal(await f.over(token), null);
  assert.equal((await f.updated(await f.code(token))).status, 200);
});

test('only an open sign-in is given a code, and the server keeps no more of them than it keeps questions', async t => {
  const f = await fixture(t, { maximumChallenges: 1, challengesPerAccount: 1 }), token = await f.person();
  assert.equal((await f.call('/auth/update-code', { data: {} })).code, 'authentication_required');
  assert.equal((await f.call('/auth/update-code', { data: { version: '9.9.9' }, token })).code, 'unexpected_field');
  assert.equal((await f.call('/auth/update-code', { token })).status, 404);
  const first = await f.code(token), other = await f.code(await f.person('bobby'));
  assert.equal((await f.updated(first)).code, taken); assert.equal((await f.updated(other, { username: 'bobby' })).status, 200);
  await f.signOut(token); assert.equal((await f.call('/auth/update-code', { data: {}, token })).code, 'session_expired');
});

test('neither a code nor its digest is ever in the database, and so in no backup', async t => {
  const f = await fixture(t), db = f.store.db, code = await f.code(await f.person()), digest = createHash('sha256').update(code).digest('hex');
  const everything = () => db.prepare("SELECT name FROM sqlite_master WHERE type='table'").all().map(({ name }) => JSON.stringify(db.prepare(`SELECT * FROM "${name}"`).all())).join('\n');
  const asked = everything(); assert.equal((await f.updated(code)).status, 200);
  for (const text of [asked, everything()]) { assert.ok(text.includes('login_succeeded')); assert.ok(!text.includes(code)); assert.ok(!text.includes(digest)); }
});

test('two-step verification: the code stands for no step, at the password or at the second one', async t => {
  const f = await twoStep(t), { secret } = await f.enroll(), step = () => totpAt(secret, Math.floor(f.now() / 30000)); f.next();
  const first = await f.verify((await f.login()).body.mfa.challengeToken, step()); assert.equal(first.status, 200);
  const token = first.body.sessionToken, issued = await f.call('/api/v1/auth/update-code', { token, data: {} }); assert.equal(issued.status, 200);
  const extra = { 'X-Multitap-Auth-Protocol': 'mfa-v1', 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': 'recovery-v1', 'X-Multitap-Update-Code': issued.body.code };
  const back = await f.call('/api/v1/auth/login', { data: { username: 'alice', password: twoStepPassword }, extra });
  assert.equal(back.status, 202); assert.equal(back.body.sessionToken, undefined); f.next();
  const verified = await f.call('/api/v1/auth/mfa/verify', { data: { challengeToken: back.body.mfa.challengeToken, code: step() }, extra });
  assert.equal(verified.status, 409); assert.equal(verified.body.error.code, taken); assert.equal((await f.call('/api/v1/auth/me', { token })).status, 200);
});
