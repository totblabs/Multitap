import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { Store } from '../src/store.mjs';
import { SessionAccess } from '../src/session-access.mjs';
import { createSessionAccessStore } from '../src/session-access-store.mjs';

for (const disabledCount of [0, 1, 1024]) test(`periodic idle cleanup reaches due enabled owners behind ${disabledCount} disabled owners`, () => {
  const store = new Store(':memory:'); let now = Date.UTC(2026, 10, 5, 7);
  try {
    const adapter = createSessionAccessStore(store, { now: () => now });
    const access = new SessionAccess({ authority: adapter.authority, now: () => now,
      policy: { idleTimeoutMs: 60000, warningMs: 10000, ...(disabledCount < 1024 ? { sweepBatch: 1 } : {}) } });
    const add = (i, disabled) => {
      const name = `sweep-fixture-${i}`, userId = store.addUser({ name, passwordHash: 'synthetic-unused-hash' });
      const hash = createHash('sha256').update(name).digest('hex');
      store.createSession(store.findUser(name), hash, now, 3600000, 'client'); access.describe(hash);
      if (disabled) access.setIdleEnabled(adapter.mintInputProof(hash, userId, 'ui'), false);
      return { hash, userId };
    };
    const disabled = Array.from({ length: disabledCount }, (_, i) => add(i, true));
    now += 1000; const due = add(disabledCount, false); now += 60001;
    assert.deepEqual(access.sweepIdle().ended.map(value => value.tokenHash), [due.hash]);
    assert.equal(store.db.prepare('SELECT 1 FROM sessions WHERE token_hash=?').get(due.hash), undefined);
    assert.equal(store.sessionRevocationReason(due.hash, now), 'session_idle_timeout');
    for (const owner of disabled) assert.equal(access.enforceCurrent(owner.hash), true);
    assert.equal(access.sweepIdle().ended.length, 0);
    if (disabled.length) {
      const owner = disabled[0]; access.setIdleEnabled(adapter.mintInputProof(owner.hash, owner.userId, 'ui'), true);
      assert.equal(access.sweepIdle().ended.length, 0, 'enabling starts a fresh acknowledged interval');
      now += 60001; assert.deepEqual(access.sweepIdle().ended.map(value => value.tokenHash), [owner.hash]);
      for (const other of disabled.slice(1)) assert.equal(access.enforceCurrent(other.hash), true);
    }
  } finally { store.close(); }
});


test('each prepared client lookup still observes fresh identity, expiry, policy and rollback', () => {
  const now = Date.UTC(2026, 10, 5, 7);
  const dbs = [new Store(':memory:'), new Store(':memory:')];
  try {
    const hash = createHash('sha256').update('current-session-lookup').digest('hex');
    for (const store of dbs) {
      const user = store.addUser({ name: 'client', passwordHash: 'synthetic-hash' });
      store.createSession(store.findUser('client'), hash, now, 3600000, 'client');
      const { authority } = createSessionAccessStore(store, { now: () => now });
      const prepare = store.db.prepare;
      let prepares = 0;
      store.db.prepare = function (sql, ...rest) {
        if (sql.includes('a.tracking_started_at AS activityStartedAt')) prepares++;
        return prepare.call(this, sql, ...rest);
      };
      const current = (at = now) => authority.currentClient(hash, at);
      assert.equal(current()?.userId, user);
      assert.equal(current(now - 1), null);
      assert.equal(current(now + 3600000), null);
      assert.equal(current(now + 3599999)?.userId, user);
      assert.equal(authority.currentClient('0'.repeat(64), now), null);
      store.db.prepare('UPDATE session_activity SET idle_enabled=0 WHERE token_hash=?').run(hash);
      assert.equal(current()?.idleEnabled, false);
      store.db.exec('BEGIN');
      try {
        store.db.prepare('UPDATE users SET disabled=1 WHERE id=?').run(user);
        assert.equal(current(), null);
      } finally { store.db.exec('ROLLBACK'); }
      assert.equal(current()?.userId, user);
      store.db.prepare('UPDATE users SET must_change_credentials=1 WHERE id=?').run(user);
      assert.equal(current(), null);
      store.db.prepare('UPDATE users SET must_change_credentials=0 WHERE id=?').run(user);
      assert.equal(current()?.userId, user);
      store.db.prepare('DELETE FROM sessions WHERE token_hash=?').run(hash);
      assert.equal(current(), null);
      assert.equal(prepares, 1, 'prepare once for this database');
    }
  } finally { for (const store of dbs) store.close(); }
});

// both-devices-v1: what the store itself sees to, whatever its caller has looked at before.
test('a sign-in that is over signs nobody out, and one whose time is up is no other device', () => {
  const store = new Store(':memory:'); let now = Date.UTC(2026, 11, 29);
  try {
    const { authority, otherDevices } = createSessionAccessStore(store, { now: () => now });
    const [pc, phone] = ['pc', 'phone'].map(name => createHash('sha256').update(name).digest('hex'));
    const userId = store.addUser({ name: 'client', passwordHash: 'synthetic-hash' });
    store.createSession(store.findUser('client'), pc, now, 3600000, 'client', { issuer: 'windows-pc-v1', loginIntent: 'interactive-v1' });
    store.createSession(store.findUser('client'), phone, now, 1800000, 'client');
    assert.deepEqual(otherDevices(pc, userId), ['phone']); assert.deepEqual(otherDevices(phone, userId), ['pc']);
    const seen = [];
    assert.deepEqual(authority.endOthers({ tokenHash: pc, userId, now, reason: 'pc_login_replaced', validateCurrent: value => { seen.push(value.tokenHash); return false; } }), []);
    assert.deepEqual(seen, [pc]); assert.deepEqual(otherDevices(pc, userId), ['phone']); assert.equal(store.sessionRevocationReason(phone, now), null);
    now += 1800000; assert.deepEqual(otherDevices(pc, userId), []); assert.deepEqual(otherDevices(phone, userId), ['pc']);
    assert.ok(store.db.prepare('SELECT 1 FROM sessions WHERE token_hash=?').get(phone), 'its row is still there');
  } finally { store.close(); }
});
