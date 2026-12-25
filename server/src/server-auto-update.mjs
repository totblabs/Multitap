import { HttpError } from './errors.mjs';
import { activePhases, compareVersion, versionPattern } from '../update/protocol.mjs';

// server-auto-update-v1: with the switch on, the broker takes a new release of
// itself the way an administrator's press of 업데이트 does, while nobody is
// connected.
//
// - Off unless an administrator turns it on (settings.server_auto_update = '1',
//   PUT /api/v1/admin/server-update/auto), and only where that press works
//   (`applySupported`: the install command's helper on Docker, or the native
//   updater).
// - It reads the signed feed every checkMs and takes a release once it has been
//   out for settleMs: one that is withdrawn within that time never comes here.
// - It waits for idleMs without a stream and without a console. A server that
//   has been behind for patienceMs waits for them no longer, however many
//   releases came out meanwhile: open streams go on after about a second
//   (session-carry.mjs). What a restart would cut in the middle (`busy`: a
//   Host's installation, a power action, a backup, a change of the server's
//   address) is always waited for; all of these end by themselves.
// - A release that did not stay on this server (rolled_back, recovery_required)
//   is not asked for again, whoever asked for it, and neither is one that ran
//   here before somebody took the server back to an older one (went_back). One
//   that was not installed at all (no download, no room) is asked for again
//   after retryMs, `tries` times in all. Each rests until an administrator
//   turns the switch off and on, or a newer release is out.
// - The end of somebody's own update that did not go through is theirs to look
//   at. After patienceMs it is put away and the switch goes on.
//
// The process that asks ends with the update, so what was asked is one settings
// row (server_auto_update_round) and the next process reads how it went.
export const serverAutoUpdateProtocol = 'server-auto-update-v1';
export const serverAutoUpdateSetting = 'server_auto_update';
export const serverAutoUpdateRoundSetting = 'server_auto_update_round';
const minute = 60000;
// A clock that was set back by less than this has not made anything old.
const slack = 5 * minute;
const marker = /^[a-z0-9_-]{1,64}$/;
const codePattern = /^[a-z][a-z0-9_]{0,63}$/;
const notKept = new Set(['rolled_back', 'recovery_required']);
// The end of an update that did not go through, while it is on the page: its operation, or the release when it ended
// before the native updater wrote one (no room). A failed read of the feed is none, and neither is one that was cut off.
const cutRead = status => status.state === 'failed' && status.errorCode === 'update_interrupted' && !status.operationId;
const endOf = status => (notKept.has(status.state) || status.state === 'interrupted' ? status.operationId ?? status.state
  : status.state === 'failed' && !cutRead(status) ? status.operationId ?? status.releaseId ?? null : null);
const isVersion = value => typeof value === 'string' && versionPattern.test(value);
// version: the release this is about; since: when it was first seen here; asked: the own request that has not ended yet;
// ended: the end (endOf) that was read already, until when it stays on the page, and whether it is a person's.
// About this server, whichever release is offered: ran: the newest one that ran here; behindAt: since when a newer one
// has waited; left: the releases that stopped, with the reason; onAt: when the switch was turned on.
const fresh = (version, more = {}) => ({ version, since: null, tries: 0, retryAt: null, asked: null, ended: null, stopped: null, ran: null, behindAt: null, left: {}, onAt: null, ...more });
const leftMost = 8;

export class ServerAutoUpdate {
  // clock: the date (a release's age, and what outlives this process); now: a clock that only goes forward.
  // version: the release this process is.
  constructor({ update, store, version = null, used = () => false, busy = () => null, clock = Date.now, now = () => performance.now(), tickMs = minute, firstMs = 2 * minute, checkMs = 30 * minute, settleMs = 30 * minute, idleMs = 5 * minute, patienceMs = 24 * 60 * minute, retryMs = 60 * minute, resultMs = 45 * minute, showMs = 30 * minute, tries = 3 }) {
    Object.assign(this, { update, store, used, busy, clock, now, tickMs, firstMs, checkMs, settleMs, idleMs, patienceMs, retryMs, resultMs, showMs, tries });
    this.usedAt = now(); this.lookAt = this.usedAt + firstMs;
    this.round = this.restore(); this.last = null; this.under = null; this.again = false; this.closed = false;
    // Known before the first look: somebody may take the server back within that time.
    if (this.enabled()) this.runs(version);
    this.timer = setInterval(() => { void this.tick(); }, tickMs); this.timer.unref?.();
  }
  close() { this.closed = true; clearInterval(this.timer); }
  enabled() { try { return this.store.setting(serverAutoUpdateSetting) === '1'; } catch { return false; } }
  async setEnabled(enabled, actor) {
    if (typeof enabled !== 'boolean') throw new HttpError(400, 'invalid_server_auto_update');
    const store = this.store, was = this.enabled();
    if (was !== enabled) {
      store.transaction(() => { store.keepSetting(serverAutoUpdateSetting, enabled ? '1' : '0'); store.audit(enabled ? 'server_auto_update_on' : 'server_auto_update_off', actor, ''); });
      this.last = null;
      // Turning it on is a person's word that what stopped the release was looked at: its end leaves the page and it is
      // tried again. A request that has not ended yet is kept.
      if (enabled) { this.round = fresh(this.round.version, { asked: this.round.asked, ended: this.round.ended && { ...this.round.ended, until: this.clock() }, onAt: this.clock() }); this.save(); this.lookAt = this.now(); }
    }
    // The page that turned it on shows where things stand, not a blank.
    if (enabled) await this.tick();
    return this.view();
  }
  restore() {
    try {
      const v = JSON.parse(this.store.setting(serverAutoUpdateRoundSetting) ?? 'null') ?? {};
      const time = value => (Number.isSafeInteger(value) && value > 0 ? value : null), id = value => (typeof value === 'string' && marker.test(value) ? value : null), code = value => (typeof value === 'string' && codePattern.test(value) ? value : null);
      // About this server: kept without a release too, as on one that has been the newest since the switch was turned on.
      const server = { ran: isVersion(v.ran) ? v.ran : null, behindAt: time(v.behindAt), onAt: time(v.onAt),
        ended: id(v.ended?.id) && time(v.ended.until) ? { id: v.ended.id, until: v.ended.until, ...(v.ended.person === true ? { person: true } : {}) } : null,
        left: Object.fromEntries((v.left && typeof v.left === 'object' ? Object.entries(v.left) : []).filter(([key, value]) => isVersion(key) && code(value)).slice(-leftMost)) };
      if (!isVersion(v.version)) return fresh(null, server);
      return fresh(v.version, { ...server, since: time(v.since), tries: Number.isSafeInteger(v.tries) && v.tries > 0 && v.tries < this.tries ? v.tries : 0, retryAt: time(v.retryAt), stopped: code(v.stopped),
        asked: isVersion(v.asked?.from) && time(v.asked.at) ? { from: v.asked.from, at: v.asked.at, operationId: id(v.asked.operationId), releaseId: id(v.asked.releaseId) } : null });
    } catch { return fresh(null); }
  }
  save() { try { this.store.keepSetting(serverAutoUpdateRoundSetting, JSON.stringify(this.round)); } catch { /* Bookkeeping I/O cannot stop the loop. */ } }
  audit(event, subject) { try { this.store.audit(event, 'server', subject); } catch { /* A record cannot fail what it is about. */ } }
  // An update of this server that was asked for here has not ended.
  installing() { return this.round.asked !== null && this.enabled(); }
  view() {
    if (!this.enabled()) return { protocol: serverAutoUpdateProtocol, enabled: false, state: 'off' };
    return { protocol: serverAutoUpdateProtocol, enabled: true, idleMs: this.idleMs, settleMs: this.settleMs, ...(this.last ?? { state: 'starting' }) };
  }
  // One look at a time. A call during a look has it run once more and ends with it.
  tick() {
    if (this.under) { this.again = true; return this.under; }
    this.under = (async () => {
      try { do { this.again = false; await this.step(); } while (this.again && !this.closed); }
      catch { /* Optional maintenance cannot break the broker; the next tick looks again. */ }
      finally { this.under = null; }
    })();
    return this.under;
  }
  async step() {
    // Kept while the switch is off too: turning it on does not take a server that somebody left a minute ago.
    if (this.used()) this.usedAt = this.now();
    if (!this.enabled() || this.now() < this.lookAt) return this.enabled() && this.last ? this.follow() : undefined;
    this.lookAt = this.now() + this.checkMs;
    return this.follow(true);
  }
  // `look`: the feed is read when its answer has grown old; otherwise only what the updater says now.
  async follow(look = false) {
    let status;
    try { status = look && this.update.discover ? await this.update.discover() : await this.update.status(); if (!isVersion(status?.currentVersion)) throw Error('update_status_invalid'); }
    catch { this.last = { state: 'unreadable' }; return; }
    if (this.closed || !this.enabled()) return;
    const next = await this.decide(status);
    if (next) this.last = { ...next, ...(status.checkedAt ? { checkedAt: status.checkedAt } : {}) };
  }
  // The release that runs. A newer one than any before: what was behind is not any more.
  runs(version) {
    const { ran } = this.round;
    if (!isVersion(version) || (ran && compareVersion(version, ran) <= 0)) return;
    this.round.ran = version; this.round.behindAt = null; this.save();
  }
  // Another release is offered. What is about this server goes on; one that stopped here before is still stopped.
  turn(version) {
    const { ended, ran, behindAt, stopped, left, onAt } = this.round;
    // The time a stopped release rested is not a wait for an idle moment.
    this.round = fresh(version, { ended, ran, behindAt: stopped ? null : behindAt, left, onAt, stopped: Object.hasOwn(left, version) ? left[version] : null });
  }
  // The release is not taken now: for good, or until the next try.
  held() {
    const { version, stopped, retryAt } = this.round;
    return stopped ? { state: 'stopped', version, code: stopped } : retryAt === null ? { state: 'starting' } : { state: 'retry', version, at: new Date(retryAt).toISOString() };
  }
  failed(code, forGood) {
    const round = this.round;
    round.asked = null; round.tries += 1; round.retryAt = null;
    if (forGood || round.tries >= this.tries) {
      round.stopped = codePattern.test(code ?? '') ? code : 'update_failed';
      const { [round.version]: _, ...others } = round.left; round.left = Object.fromEntries([...Object.entries(others), [round.version, round.stopped]].slice(-leftMost));
      this.audit('server_auto_update_stopped', `${round.version}:${round.stopped}`);
    }
    else round.retryAt = this.clock() + this.retryMs;
    this.save();
  }
  // How an own request went. True while it is still under way.
  open(status) {
    const { asked, version, ran, left, onAt } = this.round, end = endOf(status), wall = this.clock();
    if (compareVersion(status.currentVersion, version) >= 0) { this.audit('server_auto_updated', `${asked.from}>${status.currentVersion}`); this.round = fresh(version, { ran, left, onAt }); this.save(); return false; }
    // Its end is on the page now, and stays there long enough to be read. Put away before this looked, it is an end all the same.
    const own = asked.operationId ? this.update.outcome?.(asked.operationId) ?? null : null;
    if (own || (end && (end === asked.operationId || end === asked.releaseId))) {
      const { state, errorCode } = own ?? status;
      this.round.ended = { id: own ? asked.operationId : end, until: wall + this.showMs }; this.failed(errorCode ?? state, notKept.has(state)); return false;
    }
    // It ran, and an older release runs now, which no update did.
    if (!activePhases.has(status.state) && ran && compareVersion(ran, version) >= 0) { this.failed('went_back', true); return false; }
    // Nothing is known of it any more: an update takes minutes.
    if (wall - asked.at >= this.resultMs || asked.at - wall > slack) { this.failed('update_no_result', false); return false; }
    return true;
  }
  async decide(status) {
    this.runs(status.currentVersion);
    // Going back can put the data back too (the copy made before that update), which then knows of nothing newer. What
    // brought the newer release here is kept outside the data. Turning the switch on is a word given after that.
    const brought = this.update.brought?.();
    if (brought && !(this.round.onAt !== null && brought.at <= this.round.onAt)) this.runs(brought.version);
    if (this.round.asked && this.open(status)) return { state: 'updating', version: this.round.version };
    if (status.applySupported !== true) return { state: 'unsupported' };
    // The feed is being read: the next tick has its answer, and what the page says stays until then.
    if (status.state === 'checking') return this.last ? null : { state: 'starting' };
    if (activePhases.has(status.state)) return { state: 'updating' };
    const wall = this.clock(), offered = isVersion(status.latest?.version) && compareVersion(status.latest.version, status.currentVersion) > 0 ? status.latest.version : null;
    if (offered && this.round.version !== offered) this.turn(offered);
    const end = endOf(status);
    if (end) return this.shown(status, end, offered, wall);
    // A read of the feed that was cut off stays on the native updater's page until the feed is read again.
    if (cutRead(status)) { try { await this.update.check(); } catch { /* the next tick */ } return { state: 'starting' }; }
    if (status.state === 'failed') return { state: 'unreadable' };
    if (status.state === 'idle') return { state: 'starting' };
    if (status.state !== 'available' || !offered) { if (this.round.behindAt !== null) { this.round.behindAt = null; this.save(); } return { state: 'current' }; }
    return this.offer(status, wall);
  }
  // The end of an update that did not go through is on the page, and until it leaves the page nothing else is offered.
  async shown(status, end, offered, wall) {
    if (this.round.ended?.id !== end) {
      // Somebody's own. A release that did not stay is not tried again after them; with the feed unread, it is not known which that is.
      if (notKept.has(status.state)) {
        if (!offered) return { state: 'person' };
        this.round.ended = { id: end, until: wall + this.showMs }; this.failed(status.errorCode ?? status.state, true);
      // Any other end is theirs to put away (업데이트 확인), and a server that nobody looks at goes on after a day.
      } else { this.round.ended = { id: end, until: wall + this.patienceMs, person: true }; this.save(); }
    }
    const { until, person } = this.round.ended;
    // What 업데이트 확인 does. A refusal is seen again at the next tick.
    if (wall >= until || until - wall > (person ? this.patienceMs : this.showMs) + slack) { try { await this.update.check(); } catch { /* later */ } }
    return person ? { state: 'person' } : this.held();
  }
  async offer(status, wall) {
    const round = this.round, { version } = round;
    if (round.since === null || round.since > wall) { round.since = wall; this.save(); }
    // Somebody took this server back to an older release than one that ran here: nothing up to that one is taken.
    if (!round.stopped && round.ran && compareVersion(round.ran, status.currentVersion) > 0 && compareVersion(version, round.ran) <= 0) this.failed('went_back', true);
    if (round.stopped || (round.retryAt !== null && wall < round.retryAt && round.retryAt - wall <= this.retryMs + slack)) return this.held();
    // Its age by the feed's own date, or by the first look here when that date is ahead of this machine's clock.
    const released = Date.parse(status.latest.releasedAt), out = Number.isFinite(released) ? Math.min(released, round.since) : round.since;
    if (wall - out < this.settleMs) return { state: 'settling', version, at: new Date(out + this.settleMs).toISOString() };
    if (round.behindAt === null || round.behindAt > wall) { round.behindAt = wall; this.save(); }
    const reason = this.busy();
    if (reason) return { state: 'busy', version, reason };
    const inUse = this.used() === true;
    if ((inUse || this.now() - this.usedAt < this.idleMs) && wall - round.behindAt < this.patienceMs) return { state: 'waiting', version, inUse };
    let answer;
    try { answer = await this.update.apply({ releaseId: status.releaseId, fromVersion: status.currentVersion }); }
    catch (error) {
      // A person's press came first, or the offer changed: the next look sees it.
      if (error?.status === 409) return { state: 'waiting', version, inUse };
      this.failed(error?.code ?? 'server_update_unavailable', false);
      return this.held();
    }
    Object.assign(round, { asked: { from: status.currentVersion, at: wall, operationId: typeof answer?.operationId === 'string' ? answer.operationId : null, releaseId: status.releaseId }, retryAt: null }); this.save();
    this.audit('server_auto_update_requested', `${status.currentVersion}>${version}`);
    return { state: 'updating', version };
  }
}
