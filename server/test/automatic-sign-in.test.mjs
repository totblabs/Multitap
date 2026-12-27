import test from 'node:test';
import assert from 'node:assert/strict';
import { join } from 'node:path';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword } from '../src/security.mjs';
import { snapshotDatabase, sanitizeSnapshot, rebuildFromBackup } from '../src/backup-database.mjs';
import { temporaryDirectory } from './backup-fixture.mjs';

// When an app may sign in by itself with the remembered password (http.mjs finishLogin, usage.mjs loginAsksForPerson):
// the account's last sign-in decides, whatever happened to the ones before it.
const origin = 'https://automatic-sign-in.fixture.invalid', password = 'Only-a-synthetic-sign-in-fixture-7!';
const idleMs = 60000, hour = 3600000, day = 24 * hour, vaultKey = Buffer.alloc(32, 23);
let passwordHash;
async function fixture(t, path = null) {
  passwordHash ??= await hashPassword(password);
  const store = new Store(path ?? ':memory:'); let clock = Date.now(), server, base;
  if (!store.findUser('owner')) {
    const owner = store.addUser({ name: 'owner', passwordHash, role: 'admin' });
    for (const name of ['alice', 'bobby']) store.addUser({ name, passwordHash });
    store.saveSetting('proxmox_initialized', '1', owner);
  }
  async function start() {
    server = await buildServer({ store, vault: new Vault(vaultKey), publicOrigin: origin, loginLimit: 60, addressLimit: 90,
      sessionAccessOptions: { now: () => clock, policy: { idleTimeoutMs: idleMs, warningMs: 10000 } }, logger: { error: error => assert.fail(error) } });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); base = 'http://127.0.0.1:' + server.address().port;
  }
  const stop = async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); };
  const close = async () => { if (!server) return; await stop(); server = null; store.close(); };
  await start(); t.after(close);
  const call = async (path, { data, token, intent } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method: data === undefined ? 'GET' : 'POST', headers: { Origin: origin,
      ...(data === undefined ? {} : { 'Content-Type': 'application/json' }), ...(token ? { Authorization: 'Bearer ' + token } : {}),
      ...(intent ? { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': intent } : {}) }, body: data === undefined ? undefined : JSON.stringify(data) });
    const body = await response.json(); return { status: response.status, code: body.error?.code ?? null, token: body.sessionToken, body };
  };
  const signIn = (intent, username) => call('/auth/login', { data: { username, password }, intent });
  return { store, call, close,
    // An app by itself, an app from before the policy headers, and a person at the sign-in screen, who also takes the account over.
    automatic: (username = 'alice') => signIn('recovery-v1', username), old: (username = 'alice') => signIn(null, username),
    async person(username = 'alice') {
      const answer = await signIn('confirmable-v1', username); if (answer.status === 200) return answer.token;
      assert.equal(answer.code, 'login_confirmation_required');
      const next = await call('/auth/login/confirm', { data: { challengeToken: answer.body.error.details.challengeToken, confirm: true }, intent: 'confirmable-v1' });
      assert.equal(next.status, 200); return next.token;
    },
    signOut: async token => assert.equal((await call('/auth/logout', { data: {}, token })).status, 200),
    // Why this sign-in is over; null while it is not.
    over: async token => (await call('/auth/me', { token })).code,
    async leave(token) { clock += 2 * idleMs; assert.equal(await this.over(token), 'session_idle_timeout'); },
    advance: ms => { clock += ms; }, restart: async (ms = 0) => { await stop(); clock += ms; await start(); } };
}
const askedFor = 'session_reauthentication_required', taken = 'pc_login_requires_interaction';

test('a person who signed in since makes an idle sign-out and a sign-in elsewhere history: the app may sign in by itself again', async t => {
  const f = await fixture(t);
  // Left alone yesterday; signed in this morning; and now the app that updates itself signs out and comes back.
  const yesterday = await f.person(); await f.leave(yesterday); assert.equal((await f.automatic()).code, askedFor);
  const morning = await f.person(); await f.signOut(morning);
  const updated = await f.automatic(); assert.equal(updated.status, 200);
  assert.equal(await f.over(yesterday), 'session_idle_timeout', 'an app that comes back with the old sign-in is still told why it ended');
  await f.signOut(updated.token);
  // Taken over by the phone, which the person signed out of there.
  const pc = await f.person(), phone = await f.person(); await f.signOut(phone);
  assert.equal((await f.automatic()).status, 200); assert.equal(await f.over(pc), 'pc_login_replaced');
});

test('an app that was signed out for want of input stays signed out: after its reason is gone, and after a server restart', async t => {
  const f = await fixture(t), left = await f.person(); await f.leave(left);
  assert.equal((await f.automatic()).code, askedFor);
  f.advance(8 * day); await f.signOut(await f.person('bobby'));
  assert.equal(f.store.db.prepare('SELECT count(*) n FROM session_end_reasons').get().n, 0, 'kept for seven days');
  assert.equal(await f.over(left), 'session_expired'); assert.equal((await f.automatic()).code, askedFor);
  await f.restart(); assert.equal((await f.automatic()).code, askedFor);
  await f.signOut(await f.person()); assert.equal((await f.automatic()).status, 200);
});

test('an app whose account is signed in elsewhere does not take it back by itself, and neither when that sign-in was left alone or taken over', async t => {
  const f = await fixture(t); await f.person();
  const phone = await f.person(); assert.equal((await f.automatic()).code, taken); assert.equal(await f.over(phone), null);
  await f.leave(phone); assert.equal((await f.automatic()).code, askedFor);
  await f.person(); const other = await f.person(), last = await f.person(); assert.equal(await f.over(other), 'pc_login_replaced');
  assert.equal((await f.automatic()).code, taken); assert.equal(await f.over(last), null);
  await f.leave(last); assert.equal((await f.automatic()).code, askedFor);
});

test('which sign-in was the last one says their order, not a clock: ends at one moment, a clock set back, also over a restart', async t => {
  const f = await fixture(t);
  // The clock stands still: two sign-ins taken over and the third one signed out of, all at one moment.
  await f.person(); await f.person(); await f.signOut(await f.person());
  const first = await f.automatic(); assert.equal(first.status, 200); await f.leave(first.token);
  f.advance(-5000); await f.signOut(await f.person()); const second = await f.automatic(); assert.equal(second.status, 200);
  await f.leave(second.token);
  // The next sign-ins lie an hour before the last idle sign-out, and then before a sign-out by the person.
  await f.restart(-hour); await f.signOut(await f.person()); assert.equal((await f.automatic()).status, 200);
  await f.signOut(await f.person()); await f.restart(-hour); await f.leave(await f.person()); assert.equal((await f.automatic()).code, askedFor);
});

test('a restored server knows how the last sign-in ended, and lets the app of one that was still open sign in by itself', async t => {
  const open = []; t.after(async () => { for (const each of open) await each.close(); }); // before their folder goes
  const directory = temporaryDirectory(t), at = name => join(directory, name), f = await fixture(t, at('live.sqlite')); open.push(f);
  await f.leave(await f.person('alice')); await f.person('bobby');
  await snapshotDatabase(f.store.db, at('backup.sqlite')); sanitizeSnapshot(at('backup.sqlite'));
  rebuildFromBackup({ source: at('backup.sqlite'), work: at('work.sqlite'), output: at('restored.sqlite'), vaultKey });
  const restored = await fixture(t, at('restored.sqlite')); open.push(restored);
  assert.equal(restored.store.db.prepare('SELECT count(*) n FROM session_end_reasons').get().n, 0);
  assert.equal((await restored.automatic('alice')).code, askedFor); assert.equal((await restored.automatic('bobby')).status, 200);
});

test('an app from before the policy headers cannot say who signs in: held back for seven days at most, and until a person signs in elsewhere', async t => {
  const f = await fixture(t); await f.leave(await f.person()); assert.equal((await f.old()).code, askedFor);
  f.advance(8 * day); const late = await f.old(); assert.equal(late.status, 200);
  await f.leave(late.token); assert.equal((await f.old()).code, askedFor);
  await f.signOut(await f.person()); assert.equal((await f.old()).status, 200);
});

test('a sign-out by hand, one that ran out and one ended with a changed password do not hold an app back', async t => {
  const f = await fixture(t); await f.signOut(await f.person()); assert.equal((await f.automatic()).status, 200);
  const alice = f.store.findUser('alice'); f.store.changePassword('alice', alice.password_hash); assert.equal((await f.automatic()).status, 200);
  f.store.db.prepare('UPDATE sessions SET expires_at=created_at+1 WHERE user_id=?').run(alice.id); f.advance(1000);
  assert.equal((await f.automatic()).status, 200);
});
