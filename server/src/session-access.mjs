import { createHash, randomBytes as cryptoRandomBytes } from 'node:crypto';
import { performance } from 'node:perf_hooks';
import { pcLoginReplaced, signInDevice, signInsPerAccount } from './client-session-policy.mjs';

export { pcLoginReplaced };
export const sessionAccessProtocol = 'session-access-v1';
// Internal authority signal only. A deferred SQL flush is not a committed
// persistence ACK, and cannot be supplied by peer JSON or telemetry.
export const sessionInputPersistenceDeferred = Symbol('session-input-persistence-deferred');
export const sessionIdleTimeout = 'session_idle_timeout';
// A sign-in its own app went on from after its update: ended, but for nobody.
export const appUpdated = 'app_updated';
export const sessionAccessDefaults = Object.freeze({ idleTimeoutMs: 1800000, warningMs: 60000,
  persistInputIntervalMs: 5000, maximumChallenges: 1024, challengesPerAccount: 4,
  maximumActivityEntries: 4096, sweepBatch: 1024 });
const confirmationTtlMs = 120000, updateCodeTtlMs = 900000, maximumSessions = signInsPerAccount;
const hashPattern = /^[a-f0-9]{64}$/, identityPattern = /^[A-Za-z0-9_-]{1,128}$/;
const issuerPattern = /^[A-Za-z0-9_-]{1,64}$/, challengePattern = /^[A-Za-z0-9_-]{43}$/;
const digest = value => createHash('sha256').update(value).digest('hex');
const integer = (value, minimum = 0, maximum = 8640000000000000) => Number.isSafeInteger(value) && value >= minimum && value <= maximum;
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
export class SessionAccessError extends Error { constructor(code) { super(code); this.name = 'SessionAccessError'; this.code = code; } }
const fail = code => { throw new SessionAccessError(code); };
function sync(value) { if (value && typeof value.then === 'function') fail('session_access_authority_must_be_synchronous'); return value; }
function accountFingerprint(value) {
  if (!value || typeof value.id !== 'string' || !identityPattern.test(value.id) || typeof value.password_hash !== 'string' ||
      value.password_hash.length < 1 || value.password_hash.length > 4096 || value.disabled !== 0 || value.must_change_credentials !== 0) fail('login_confirmation_stale');
  const authorizationRevision = value.authorization_revision ?? 0;
  if (!integer(authorizationRevision)) fail('login_confirmation_stale');
  return { accountId: value.id, passwordFingerprint: digest(value.password_hash), authorizationRevision };
}
function sessions(value, userId) {
  if (!Array.isArray(value) || value.length > maximumSessions) fail('session_access_unavailable');
  const seen = new Set();
  return value.map(row => {
    if (!row || typeof row.tokenHash !== 'string' || !hashPattern.test(row.tokenHash) || row.userId !== userId || row.purpose !== 'client' ||
        typeof row.issuer !== 'string' || !issuerPattern.test(row.issuer) || !integer(row.createdAt) || seen.has(row.tokenHash)) fail('session_access_unavailable');
    seen.add(row.tokenHash);
    return { tokenHash: row.tokenHash, userId, purpose: 'client', issuer: row.issuer, createdAt: row.createdAt };
  }).sort((a, b) => a.tokenHash.localeCompare(b.tokenHash, 'en'));
}
function newSession(value, now) {
  if (!value || Object.keys(value).sort().join(',') !== 'issuer,tokenHash,ttlMs' || typeof value.tokenHash !== 'string' || !hashPattern.test(value.tokenHash) ||
      typeof value.issuer !== 'string' || !issuerPattern.test(value.issuer) || !integer(value.ttlMs, 1, 7 * 86400000) || !integer(now + value.ttlMs)) fail('invalid_session_access_input');
  return Object.freeze({ tokenHash: value.tokenHash, issuer: value.issuer, purpose: 'client', createdAt: now, expiresAt: now + value.ttlMs });
}

// Time synchronisation can set the server's clock back (after a paused VM,
// for one). A sign-in or input stored a moment ago would then lie in the
// future, and the checks below refuse such a row as damaged: people who were
// typing lost their stream and were signed out. This clock never goes back:
// while the wall clock is behind the latest time it has given, it goes on
// from there by the time that really passes. If it stood still instead, a
// server clock that had been hours ahead for a moment would let every sign-in
// live for as many hours longer.
// Whoever stores or checks the times of a sign-in reads one and the same.
// `from` is the latest time already stored, and `wall` says when a time of
// this clock is by the wall clock: for records, and for whoever is told.
export function forwardClock(now = Date.now, { monotonic = () => performance.now(), from = 0 } = {}) {
  let latest = from, base = from, since = monotonic(), ahead = 0;
  const clock = () => {
    const at = now(), tick = monotonic(); if (!integer(at) || !Number.isFinite(tick)) fail('session_access_clock_unavailable');
    if (at < latest || ahead) latest = base + Math.floor(tick - since);
    if (at >= latest) { latest = base = at; since = tick; }
    ahead = latest - at;
    return latest;
  };
  clock.wall = at => { clock(); return at - ahead; };
  return clock;
}

// This module owns no database schema, HTTP route, password verification or
// peer-activity parser. Mandatory synchronous adapters are server authority.
// commitLogin/endIdleCAS MUST call validateCurrent with fresh actual Store rows
// inside the SAME transaction that changes authentication and terminal reasons.
export class SessionAccess {
  #authority; #time; #run; #random; #policy; #challenges = new Map(); #direct = new WeakMap(); #activity = new Map(); #updateCodes = new Map();
  constructor({ authority, now = Date.now, monotonic = () => performance.now(), randomBytes = cryptoRandomBytes, policy = {} } = {}) {
    for (const name of ['account', 'clientSessions', 'commitLogin', 'endOthers', 'currentClient', 'acceptedInput', 'persistInputCAS', 'endIdleCAS', 'idleCandidates', 'setIdleEnabledCAS']) {
      if (typeof authority?.[name] !== 'function') fail('session_access_authority_required');
    }
    if (typeof now !== 'function' || typeof monotonic !== 'function' || typeof randomBytes !== 'function' || !policy || typeof policy !== 'object' || Array.isArray(policy) ||
        Object.keys(policy).some(key => !Object.hasOwn(sessionAccessDefaults, key))) fail('invalid_session_access_policy');
    const p = { ...sessionAccessDefaults, ...policy };
    if (!integer(p.idleTimeoutMs, 60000, 7 * 86400000) || !integer(p.warningMs, 0, p.idleTimeoutMs - 1) ||
        !integer(p.persistInputIntervalMs, 1, 30000) || !integer(p.maximumChallenges, 1, 10000) ||
        !integer(p.challengesPerAccount, 1, p.maximumChallenges) || !integer(p.maximumActivityEntries, 1, 100000) || !integer(p.sweepBatch, 1, 10000)) fail('invalid_session_access_policy');
    this.#authority = authority; this.#time = forwardClock(now); this.#run = monotonic; this.#random = randomBytes; this.#policy = Object.freeze(p);
  }
  #prune(now) { for (const [key, value] of this.#challenges) if (now >= value.expiresAt || now < value.issuedAt) this.#challenges.delete(key); }
  // The sign-ins a new one takes the place of (both-devices-v1, client-session-policy.mjs): those of its own kind of
  // device where it comes in beside the other, all of them where it cannot.
  #replaces(bound, rows) { return bound.device === null ? rows : rows.filter(row => signInDevice(row.issuer) === bound.device); }
  #currentBound(bound, now) {
    const current = accountFingerprint(sync(this.#authority.account(bound.accountId, now)));
    if (!same(current, { accountId: bound.accountId, passwordFingerprint: bound.passwordFingerprint, authorizationRevision: bound.authorizationRevision }) ||
        !same(this.#replaces(bound, sessions(sync(this.#authority.clientSessions(bound.accountId, now)), bound.accountId)), bound.expectedSessions)) fail('login_confirmation_stale');
  }
  // verifiedAccountSnapshot comes only from Root's successful password/MFA job.
  // It is not a peer JSON object or an assertion of authentication.
  // beside: the device this sign-in is of ('pc' or 'phone'), when the
  // account's other device may stay signed in; null where it may not.
  begin(verifiedAccountSnapshot, { beside = null } = {}) {
    if (![null, 'pc', 'phone'].includes(beside)) fail('invalid_session_access_input');
    const now = this.#time(); this.#prune(now);
    const bound = { ...accountFingerprint(verifiedAccountSnapshot), device: beside, issuedAt: now, expiresAt: now + confirmationTtlMs };
    bound.expectedSessions = this.#replaces(bound, sessions(sync(this.#authority.clientSessions(bound.accountId, now)), bound.accountId));
    this.#currentBound(bound, now);
    if (!bound.expectedSessions.length) {
      const admission = Object.freeze(Object.create(null)); this.#direct.set(admission, bound);
      return { kind: 'ready', protocol: sessionAccessProtocol, admission };
    }
    if (this.#challenges.size >= this.#policy.maximumChallenges ||
        [...this.#challenges.values()].filter(value => value.accountId === bound.accountId).length >= this.#policy.challengesPerAccount) fail('login_confirmation_limit');
    for (let i = 0; i < 4; ++i) {
      const bytes = this.#random(32); if (!Buffer.isBuffer(bytes) || bytes.length !== 32) fail('session_access_random_unavailable');
      const challenge = bytes.toString('base64url'), key = digest(challenge);
      if (this.#challenges.has(key)) continue;
      this.#challenges.set(key, bound);
      return { kind: 'confirmation-required', protocol: sessionAccessProtocol, challenge, expiresAt: new Date(bound.expiresAt).toISOString(), sessions: bound.expectedSessions.length };
    }
    fail('session_access_random_unavailable');
  }
  // Only a trusted server callback receives the exact existing-session
  // snapshot. This adds no peer route or authentication/confirmation action.
  describeConfirmation(challenge, describe) {
    if (typeof challenge !== 'string' || !challengePattern.test(challenge) || typeof describe !== 'function') fail('login_confirmation_invalid');
    const now = this.#time(), bound = this.#challenges.get(digest(challenge));
    if (!bound) fail('login_confirmation_invalid');
    if (now < bound.issuedAt || now >= bound.expiresAt) fail('login_confirmation_expired');
    this.#currentBound(bound, now);
    return sync(describe(structuredClone(bound.expectedSessions)));
  }
  #commit(bound, value, now, reason = pcLoginReplaced) {
    if (now < bound.issuedAt || now >= bound.expiresAt) fail('login_confirmation_expired');
    this.#currentBound(bound, now);
    const next = newSession(value, now);
    if (bound.expectedSessions.some(row => row.tokenHash === next.tokenHash) || (bound.device !== null && signInDevice(next.issuer) !== bound.device)) fail('invalid_session_access_input');
    let checked = false;
    const validateCurrent = actual => {
      const current = accountFingerprint(actual?.account);
      if (!same(current, { accountId: bound.accountId, passwordFingerprint: bound.passwordFingerprint, authorizationRevision: bound.authorizationRevision }) ||
          !same(this.#replaces(bound, sessions(actual?.currentSessions, bound.accountId)), bound.expectedSessions)) fail('login_confirmation_stale');
      if (!integer(actual?.totalSessionCount, bound.expectedSessions.length, maximumSessions) ||
          actual.totalSessionCount - bound.expectedSessions.length + 1 > maximumSessions) fail('active_session_limit');
      checked = true; return true;
    };
    const committed = sync(this.#authority.commitLogin({ accountId: bound.accountId, passwordFingerprint: bound.passwordFingerprint,
      expectedSessions: structuredClone(bound.expectedSessions), newSession: next, reason, validateCurrent }));
    if (!checked || committed !== true) fail('session_access_commit_unverified');
    for (const row of bound.expectedSessions) this.#activity.delete(row.tokenHash);
    return { created: true, protocol: sessionAccessProtocol, replaced: bound.expectedSessions.length, reason: bound.expectedSessions.length ? reason : null, expiresAt: new Date(next.expiresAt).toISOString() };
  }
  commitDirect(admission, value) {
    const bound = admission && typeof admission === 'object' ? this.#direct.get(admission) : null;
    if (!bound) fail('login_confirmation_invalid'); this.#direct.delete(admission);
    return this.#commit(bound, value, this.#time());
  }
  confirm(challenge, value) {
    const now = this.#time();
    if (typeof challenge !== 'string' || !challengePattern.test(challenge)) fail('login_confirmation_invalid');
    const key = digest(challenge), bound = this.#challenges.get(key); this.#challenges.delete(key);
    if (!bound) fail('login_confirmation_invalid');
    return this.#commit(bound, value, now);
  }
  // both-devices-v1: whoever is signed in here signs the account's other
  // devices out. They end as at a sign-in that takes their place, and their
  // apps do not come back by themselves either (usage.mjs loginAsksForPerson).
  // Input is what proves a person, and it is reported on its own.
  endOthers(hash) {
    const now = this.#time(), own = this.describe(hash) ? this.#client(hash, now) : null;
    if (!own) fail('session_expired');
    let checked = false, current = false;
    const validateCurrent = actual => {
      checked = true;
      current = !!actual && actual.tokenHash === own.tokenHash && actual.userId === own.userId && actual.purpose === 'client' && actual.createdAt === own.createdAt;
      return current;
    };
    const ended = sync(this.#authority.endOthers({ tokenHash: hash, userId: own.userId, now, reason: pcLoginReplaced, validateCurrent }));
    if (!checked || !Array.isArray(ended) || (!current && ended.length) || ended.some(value => typeof value !== 'string' || !hashPattern.test(value) || value === hash)) fail('session_access_commit_unverified');
    if (!current) fail('session_expired');
    for (const value of ended) this.#activity.delete(value);
    return { ended: ended.length };
  }
  cancel(challenge) {
    if (typeof challenge !== 'string' || !challengePattern.test(challenge)) fail('login_confirmation_invalid');
    return { cancelled: this.#challenges.delete(digest(challenge)) };
  }
  // update-sign-in-v1. Android replaces an app without a word to it: the app
  // cannot sign out in time, and has to stay signed in while the person may
  // still say no. Just before, it takes a one-time code for its own sign-in;
  // the version that starts next ends exactly that sign-in with it, without
  // the question (continueUpdated). One per sign-in, the newest, its digest
  // only and only here: after a restart the server asks as without one.
  issueUpdateCode(hash) {
    const now = this.#time(); if (!this.describe(hash)) fail('session_expired');
    for (const [key, value] of this.#updateCodes) if (!this.#updateCodeCounts(value, now)) this.#updateCodes.delete(key);
    const bytes = this.#random(32); if (!Buffer.isBuffer(bytes) || bytes.length !== 32) fail('session_access_random_unavailable');
    const code = bytes.toString('base64url'); this.#updateCodes.delete(hash);
    if (this.#updateCodes.size >= this.#policy.maximumChallenges) this.#updateCodes.delete(this.#updateCodes.keys().next().value);
    this.#updateCodes.set(hash, { code: digest(code), until: now + updateCodeTtlMs, runUntil: this.#run() + updateCodeTtlMs });
    return { protocol: 'update-sign-in-v1', code, expiresInMs: updateCodeTtlMs };
  }
  // By both clocks: this one stands still after the wall clock was set back,
  // the monotonic one while the machine was paused.
  #updateCodeCounts(value, now) { return now < value.until && this.#run() < value.runUntil; }
  // The code answers begin()'s question; it proves nobody's password. Null,
  // and nothing changed, unless it is the code of the only sign-in the
  // question is about, and that one is still in use.
  continueUpdated(challenge, code, value) {
    const now = this.#time(), key = digest(challenge), bound = this.#challenges.get(key);
    const own = bound?.expectedSessions.length === 1 ? bound.expectedSessions[0].tokenHash : null, issued = this.#updateCodes.get(own);
    if (!issued || typeof code !== 'string' || digest(code) !== issued.code || !this.#updateCodeCounts(issued, now) || !this.describe(own)) return null;
    this.#updateCodes.delete(own); this.#challenges.delete(key);
    return this.#commit(bound, value, now, appUpdated);
  }
  #client(hash, now) {
    if (typeof hash !== 'string' || !hashPattern.test(hash)) fail('invalid_session_access_input');
    const row = sync(this.#authority.currentClient(hash, now));
    if (row == null) { this.#activity.delete(hash); return null; }
    if (row.tokenHash !== hash || typeof row.userId !== 'string' || !identityPattern.test(row.userId) || row.purpose !== 'client' ||
        typeof row.idleEnabled !== 'boolean' ||
        !integer(row.createdAt) || !integer(row.expiresAt, row.createdAt + 1) || !integer(row.activityStartedAt, row.createdAt, now) ||
        (row.lastInputAt !== null && !integer(row.lastInputAt, row.activityStartedAt, now))) fail('session_activity_unavailable');
    if (row.expiresAt <= now) { this.#activity.delete(hash); return null; }
    const cached = this.#activity.get(hash);
    if (cached && (cached.userId !== row.userId || cached.createdAt !== row.createdAt)) this.#activity.delete(hash);
    return row;
  }
  #last(row) { return Math.max(row.activityStartedAt, row.lastInputAt ?? row.activityStartedAt, this.#activity.get(row.tokenHash)?.lastInputAt ?? 0); }
  #descriptor(row, now) {
    const deadline = this.#last(row) + this.#policy.idleTimeoutMs;
    return { protocol: sessionAccessProtocol, serverTime: new Date(now).toISOString(), idleDeadline: row.idleEnabled ? new Date(deadline).toISOString() : null,
      warningAt: row.idleEnabled ? new Date(deadline - this.#policy.warningMs).toISOString() : null,
      idleTimeoutMs: this.#policy.idleTimeoutMs, warningMs: this.#policy.warningMs, idleEnabled: row.idleEnabled };
  }
  #persist(row, cached, now) {
    if (!cached.dirty || now - cached.lastPersistAt < this.#policy.persistInputIntervalMs) return;
    const saved = sync(this.#authority.persistInputCAS({ tokenHash: row.tokenHash, userId: row.userId, createdAt: row.createdAt,
      expectedLastInputAt: row.lastInputAt, lastInputAt: cached.lastInputAt, now }));
    // Preserve both dirty state and the last confirmed persistence time. The
    // current/idle guard still uses this exact accepted-input cache normally.
    if (saved === sessionInputPersistenceDeferred) return;
    if (saved !== true) fail('session_activity_unavailable');
    // Throttle by the actual persisted input timestamp, not a delayed flush's
    // wall time: otherwise a first input after a long quiet period could be
    // left far newer than durable state immediately after that stale flush.
    cached.lastPersistAt = cached.lastInputAt; cached.dirty = false;
  }
  #endIdle(row, now) {
    let checked = false, approved = false;
    const validateCurrent = actual => {
      checked = true;
      if (!actual || actual.tokenHash !== row.tokenHash || actual.userId !== row.userId || actual.purpose !== 'client' || actual.idleEnabled !== true || actual.createdAt !== row.createdAt || !integer(actual.expiresAt, row.createdAt + 1) || actual.expiresAt <= now ||
          !integer(actual.activityStartedAt, row.createdAt, now) || (actual.lastInputAt !== null && !integer(actual.lastInputAt, actual.activityStartedAt, now))) return false;
      approved = now >= this.#last(actual) + this.#policy.idleTimeoutMs;
      return approved;
    };
    const ended = sync(this.#authority.endIdleCAS({ tokenHash: row.tokenHash, userId: row.userId, createdAt: row.createdAt, now, reason: sessionIdleTimeout, validateCurrent }));
    if (!checked || typeof ended !== 'boolean' || (ended && !approved)) fail('session_access_commit_unverified');
    if (ended) this.#activity.delete(row.tokenHash);
    return ended;
  }
  recordAcceptedInput(proof) {
    const now = this.#time(), accepted = sync(this.#authority.acceptedInput(proof, now));
    if (!accepted || typeof accepted.tokenHash !== 'string' || !hashPattern.test(accepted.tokenHash) || typeof accepted.userId !== 'string' || !identityPattern.test(accepted.userId) || !['ui', 'remote-input'].includes(accepted.kind)) fail('session_activity_not_admitted');
    let row = this.#client(accepted.tokenHash, now);
    if (!row || row.userId !== accepted.userId) fail('session_expired');
    // Never let resumed activity revive an already idle-expired session.
    if (row.idleEnabled && now >= this.#last(row) + this.#policy.idleTimeoutMs) {
      if (this.#endIdle(row, now)) fail(sessionIdleTimeout);
      row = this.#client(accepted.tokenHash, now);
      if (!row || (row.idleEnabled && now >= this.#last(row) + this.#policy.idleTimeoutMs)) fail('session_activity_unavailable');
    }
    let cached = this.#activity.get(row.tokenHash);
    if (!cached) cached = { userId: row.userId, createdAt: row.createdAt, lastInputAt: now, lastPersistAt: 0, dirty: true, warnedDeadline: null };
    cached.lastInputAt = Math.max(cached.lastInputAt, now); cached.dirty = true; cached.warnedDeadline = null;
    if (this.#activity.has(row.tokenHash) || this.#activity.size < this.#policy.maximumActivityEntries) this.#activity.set(row.tokenHash, cached);
    else cached.lastPersistAt = 0; // Capacity fallback persists this event; never evict dirty state.
    this.#persist(row, cached, now);
    const current = this.#client(row.tokenHash, now); if (!current) fail('session_expired');
    return this.#descriptor(current, now);
  }
  // Raw authority.currentClient must not call Store.authenticate: the latter
  // may invoke enforceCurrent as its trusted client-only authentication guard.
  describe(hash) {
    const now = this.#time(), row = this.#client(hash, now);
    return !row || (row.idleEnabled && now >= this.#last(row) + this.#policy.idleTimeoutMs) ? null : this.#descriptor(row, now);
  }
  enforceCurrent(hash) {
    try {
      const now = this.#time(); let row = this.#client(hash, now); if (!row) return false;
      const cached = this.#activity.get(hash); if (cached) { this.#persist(row, cached, now); row = this.#client(hash, now); if (!row) return false; }
      if (!row.idleEnabled || now < this.#last(row) + this.#policy.idleTimeoutMs) return true;
      if (this.#endIdle(row, now)) return false;
      row = this.#client(hash, now);
      return !!row && (!row.idleEnabled || now < this.#last(row) + this.#policy.idleTimeoutMs);
    } catch { return false; }
  }
  sweepIdle() {
    const now = this.#time(), candidates = sync(this.#authority.idleCandidates(now, this.#policy.sweepBatch));
    if (!Array.isArray(candidates) || candidates.length > this.#policy.sweepBatch || new Set(candidates).size !== candidates.length || candidates.some(hash => typeof hash !== 'string' || !hashPattern.test(hash))) fail('session_activity_unavailable');
    const result = { ended: [], warnings: [], unavailable: [] };
    for (const hash of candidates) {
      try {
        let row = this.#client(hash, now); if (!row) continue;
        const cached = this.#activity.get(hash); if (cached) { this.#persist(row, cached, now); row = this.#client(hash, now); if (!row) continue; }
        if (!row.idleEnabled) continue;
        const deadline = this.#last(row) + this.#policy.idleTimeoutMs;
        if (now >= deadline) {
          if (this.#endIdle(row, now)) result.ended.push({ tokenHash: hash, userId: row.userId, reason: sessionIdleTimeout });
          continue;
        }
        if (now >= deadline - this.#policy.warningMs && cached?.warnedDeadline !== deadline) {
          if (cached) cached.warnedDeadline = deadline;
          else if (this.#activity.size < this.#policy.maximumActivityEntries) this.#activity.set(hash, { userId: row.userId, createdAt: row.createdAt,
            lastInputAt: this.#last(row), lastPersistAt: 0, dirty: false, warnedDeadline: deadline });
          result.warnings.push({ tokenHash: hash, userId: row.userId, ...this.#descriptor(row, now) });
        }
      } catch (error) { result.unavailable.push({ tokenHash: hash, code: error instanceof SessionAccessError ? error.code : 'session_activity_unavailable' }); }
    }
    return result;
  }
  // Only a server-minted authenticated UI proof can change THIS session's
  // policy. A successful explicit toggle is itself real accepted UI activity;
  // unlike high-frequency remote input it is durably written in the same CAS.
  setIdleEnabled(proof, enabled) {
    if (typeof enabled !== 'boolean') fail('invalid_session_access_input');
    const now = this.#time(), accepted = sync(this.#authority.acceptedInput(proof, now));
    if (!accepted || typeof accepted.tokenHash !== 'string' || !hashPattern.test(accepted.tokenHash) ||
        typeof accepted.userId !== 'string' || !identityPattern.test(accepted.userId) || accepted.kind !== 'ui') fail('session_activity_not_admitted');
    let row = this.#client(accepted.tokenHash, now);
    if (!row || row.userId !== accepted.userId) fail('session_expired');
    if (row.idleEnabled && now >= this.#last(row) + this.#policy.idleTimeoutMs) {
      if (this.#endIdle(row, now)) fail(sessionIdleTimeout);
      row = this.#client(accepted.tokenHash, now);
      if (!row || (row.idleEnabled && now >= this.#last(row) + this.#policy.idleTimeoutMs)) fail('session_activity_unavailable');
    }
    let checked = false, approved = false;
    const validateCurrent = actual => {
      checked = true;
      approved = !!actual && actual.tokenHash === row.tokenHash && actual.userId === row.userId && actual.purpose === 'client' &&
        actual.createdAt === row.createdAt && actual.idleEnabled === row.idleEnabled && actual.lastInputAt === row.lastInputAt && actual.activityStartedAt === row.activityStartedAt &&
        integer(actual.expiresAt, row.createdAt + 1) && actual.expiresAt > now && integer(actual.activityStartedAt, row.createdAt, now) &&
        (actual.lastInputAt === null || integer(actual.lastInputAt, actual.activityStartedAt, now)) &&
        (!actual.idleEnabled || now < this.#last(actual) + this.#policy.idleTimeoutMs);
      return approved;
    };
    const saved = sync(this.#authority.setIdleEnabledCAS({ tokenHash: row.tokenHash, userId: row.userId, createdAt: row.createdAt,
      expectedIdleEnabled: row.idleEnabled, expectedLastInputAt: row.lastInputAt, enabled, lastInputAt: now, now, validateCurrent }));
    if (!checked || !approved || saved !== true) fail('session_access_commit_unverified');
    // No stale warned deadline or dirty pre-toggle timestamp survives a durable
    // toggle. Real input while disabled is otherwise still tracked/coalesced.
    this.#activity.delete(row.tokenHash);
    const current = this.#client(row.tokenHash, now);
    if (!current || current.userId !== row.userId || current.createdAt !== row.createdAt || current.idleEnabled !== enabled || current.lastInputAt !== now) fail('session_access_commit_unverified');
    return this.#descriptor(current, now);
  }
}

export function terminalSessionReason(value) { return value === pcLoginReplaced || value === sessionIdleTimeout ? value : null; }
