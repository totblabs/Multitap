import { HttpError } from './errors.mjs';
import { compareReleaseVersions } from './downloads.mjs';

// host-auto-update-v1: with the switch on, the broker itself asks the Hosts of
// virtual machines nobody uses to update to the latest published Host.
//
// - Off unless an administrator turns it on (settings.host_auto_update = '1',
//   PUT /api/v1/admin/host-updates/auto).
// - It never ends a connection and never waits for one to end. It asks as an
//   update without disconnecting does, and only a desktop whose Host has been
//   connected, with no connection, console or power action, for idleMs. A
//   request the Host puts off is taken back at once: that desktop is in use.
// - One desktop first. Until that Host has run the new version, connected
//   without a break, for settleMs, nobody else is asked. If its installer was
//   started and it does not get there within proofMs, the version stops.
//   A request to it that ended without an answer leaves it the first as well,
//   for proofMs: whether its Host began is not known until that Host shows it.
// - After that proof up to `parallel` at a time; after the first failure one
//   at a time; `failures` failures stop the version. Stopped until an
//   administrator turns the switch off and on, or a newer Host is published.
// - How an own request ended:
//     done       the Host runs the version
//     occupied   the desktop was busy at that moment (somebody connected, or
//                another program was being installed there and the installer
//                gave up its wait): it waits its idle time again, and after
//                `tries` such answers it is left to a person
//     unreached  the request or the download did not get through before the
//                installer began: the desktop waits its idle time again (an
//                answer that comes late is followed), then it is asked again,
//                up to `tries` times; before the proof `tries` of these in
//                all stop the version
//     failed     anything else, and every other end after the installer began
//   A failed desktop is not asked again for that version.
// - Virtual machines only. A local PC has a person in front of it whom the
//   broker cannot see; its Host is updated by an administrator or its user.
//
// Which desktops it takes on once their Host is back (`later`): the desktop list
// marks them (hostUpdate.auto), so that nobody turns a desktop on only for this.
//
// What was asked and how it ended is in the audit log like every other Host
// update (host_update_requested ...:auto, actor "server"). The round's own
// bookkeeping is one settings row, kept so that a restart of the broker
// neither asks a failed desktop again nor forgets the first one.
export const hostAutoUpdateProtocol = 'host-auto-update-v1';
export const hostAutoUpdateSetting = 'host_auto_update';
export const hostAutoUpdateRoundSetting = 'host_auto_update_round';
const running = new Set(['waiting', 'dispatched', 'accepted', 'downloading', 'verifying', 'installing']);
// The Host already runs this version or a newer one.
const satisfied = new Set(['not_newer', 'same_version']);
const occupied = new Set(['busy', 'session_active', 'wait_expired', 'installer_busy']);
const unreached = new Set(['host_disconnected', 'host_no_response', 'host_no_progress', 'download_failed']);

// How an operation this module asked for ended: 'running', 'done', 'occupied',
// 'unreached' or 'failed'. began: its installer was started. One that never came to its turn (installer_busy)
// has touched nothing: that is the desktop's moment, not the version's fault.
export function hostAutoUpdateVerdict(operation, began = false) {
  if (running.has(operation.status)) return 'running';
  if (operation.status === 'completed' || satisfied.has(operation.code)) return 'done';
  if (began && operation.code !== 'installer_busy') return 'failed';
  return occupied.has(operation.code) ? 'occupied' : unreached.has(operation.code) ? 'unreached' : 'failed';
}

const fresh = version => ({ version, tries: {}, open: {}, failed: [], stopped: false, stoppedBy: null, first: null, spent: false, proven: false, misses: 0, strikes: 0 });

export class HostAutoUpdates {
  // now: a clock that only goes forward (nothing here is a date; a corrected system clock must not make a desktop idle).
  constructor(relay, updates, { now = () => performance.now(), tickMs = 15000, idleMs = 10 * 60000, settleMs = 2 * 60000, proofMs = 10 * 60000, parallel = 3, failures = 2, tries = 2, hold = () => false, onChange = () => {} } = {}) {
    // hold: this server is being updated (http.mjs), and nobody new is asked until it is back.
    Object.assign(this, { relay, updates, now, tickMs, idleMs, settleMs, proofMs, parallel, failures, tries, hold, onChange });
    // A broker that has just started knows nothing of the minutes before: every desktop counts as used at its start.
    this.startedAt = now(); this.usedAt = new Map();
    // Each Host's present connection and when it was first seen: a desktop that was just started is not idle yet.
    this.hostAt = new Map();
    // The operation this module last asked for on each desktop, to tell its own attempt from a person's, and those whose installer began.
    this.mine = new Map(); this.began = new Set();
    this.round = this.restore(); this.last = null; this.stepping = false; this.again = false; this.under = null; this.pending = null; this.closed = false;
    // Since when the first desktop's proof is awaited.
    this.proofSince = this.round.spent && !this.round.proven ? this.startedAt : null;
    // The first desktop while its request has ended without an answer: { id, since }.
    this.unsure = null;
    // The desktops without their Host that are this module's once it is back, as of the last look.
    this.away = new Set();
    // Turned on by a person since the last look: a catalogue older than the round is taken as it is.
    this.adopt = false;
    // Every state of its own requests, at the moment it is taken (a look every tickMs would miss what a person's next request replaces).
    this.hook = operation => this.observe(operation); updates.watchers.add(this.hook);
    this.timer = setInterval(() => { void this.tick(); }, tickMs); this.timer.unref();
  }
  close() { this.closed = true; clearInterval(this.timer); if (this.pending) clearImmediate(this.pending); this.updates.watchers.delete(this.hook); }
  enabled() { try { return this.relay.store.setting(hostAutoUpdateSetting) === '1'; } catch { return false; } }
  // Without its Host now, and asked by this module when it is back with an older version. (Which one it runs is not known before.)
  later(desktopId) { return this.away.has(desktopId) && !this.round.stopped && this.enabled(); }
  // A connection, a console or a power action on the desktop, told when it happens (a look every tickMs misses a short one).
  used(desktopId) { if (typeof desktopId === 'string') this.usedAt.set(desktopId, this.now()); }
  async setEnabled(enabled, actor) {
    if (typeof enabled !== 'boolean') throw new HttpError(400, 'invalid_host_auto_update');
    const store = this.relay.store, was = this.enabled();
    if (was !== enabled) store.transaction(() => { store.keepSetting(hostAutoUpdateSetting, enabled ? '1' : '0'); store.audit(enabled ? 'host_auto_update_on' : 'host_auto_update_off', actor, ''); });
    // Turning it on goes on: what stopped the version is the administrator's to have looked at. The desktops that
    // failed stay out for this version and the others may be asked again. A first desktop that failed is done with,
    // and another goes first; one that is under way, awaited or of unknown fate stays the first.
    if (enabled && !was) {
      const round = this.round; round.stopped = false; round.stoppedBy = null; round.strikes = 0; round.misses = 0;
      for (const id of Object.keys(round.tries)) if (!(id in round.open)) delete round.tries[id];
      if (!round.proven && round.first && round.failed.some(item => item.desktopId === round.first)) { round.first = null; round.spent = false; this.unsure = null; }
      // The time a proof may take counts from now: nothing was judged while the switch was off.
      this.proofSince = null; this.adopt = true;
      this.save(); this.last = null;
    }
    if (!enabled) this.last = null;
    // The page that turned it on shows where things stand, not a blank.
    else await this.tick();
    return this.view();
  }
  restore() {
    try {
      const value = JSON.parse(this.relay.store.setting(hostAutoUpdateRoundSetting) ?? 'null');
      if (!value || typeof value !== 'object' || typeof value.version !== 'string' || !/^\d{1,6}\.\d{1,6}\.\d{1,6}$/.test(value.version)) return fresh(null);
      const id = /^[A-Za-z0-9_-]{1,128}$/, tries = {}, count = number => Number.isSafeInteger(number) && number > 0 && number <= 100 ? number : 0;
      for (const [key, number] of Object.entries(value.tries ?? {})) if (id.test(key) && count(number)) tries[key] = number;
      const failed = (Array.isArray(value.failed) ? value.failed : []).filter(item => item && id.test(item.desktopId ?? '') && /^[a-z_]{0,48}$/.test(item.code ?? '')).slice(-64).map(item => ({ desktopId: item.desktopId, code: item.code }));
      const first = id.test(value.first ?? '') ? value.first : null;
      const stoppedBy = value.stopped === true && value.stoppedBy && id.test(value.stoppedBy.desktopId ?? '') && /^[a-z_]{0,48}$/.test(value.stoppedBy.code ?? '') ? { desktopId: value.stoppedBy.desktopId, code: value.stoppedBy.code } : null;
      // The operations themselves were in memory. A first desktop whose installer had begun is still awaited; one
      // that had only been asked is judged by nothing, and another may go first.
      return { ...fresh(value.version), tries, failed, stopped: value.stopped === true, stoppedBy, first, spent: !!first && value.spent === true, proven: value.proven === true, misses: count(value.misses), strikes: count(value.strikes) };
    } catch { return fresh(null); }
  }
  save() {
    const { version, tries, failed, stopped, stoppedBy, first, spent, proven, misses, strikes } = this.round;
    try { this.relay.store.keepSetting(hostAutoUpdateRoundSetting, JSON.stringify({ version, tries, failed, stopped, stoppedBy, first, spent, proven, misses, strikes })); } catch { /* Bookkeeping I/O cannot stop the loop. */ }
  }
  view() {
    if (!this.enabled()) return { protocol: hostAutoUpdateProtocol, enabled: false, state: 'off' };
    return { protocol: hostAutoUpdateProtocol, enabled: true, idleMs: this.idleMs, settleMs: this.settleMs, ...(this.last ?? { state: 'starting' }) };
  }
  // One look at a time. A call during a look has it run once more and ends with it.
  tick() {
    if (this.stepping) { this.again = true; return this.under; }
    this.stepping = true;
    this.under = (async () => {
      try { do { this.again = false; await this.step(); } while (this.again && !this.closed); }
      catch { /* Optional maintenance cannot break the broker; the next tick looks again. */ }
      finally { this.stepping = false; }
    })();
    return this.under;
  }
  soon() {
    if (this.stepping) { this.again = true; return; }
    if (this.pending || this.closed) return;
    this.pending = setImmediate(() => { this.pending = null; if (!this.closed) void this.tick(); });
  }
  // An own request took a state (HostUpdates.watchers).
  observe(operation) {
    const id = operation?.desktopId, round = this.round;
    if (!operation || operation.source !== 'auto') return;
    // Put off (by the Host, which has a connection, or by this broker): nothing this module asked for waits for a
    // desktop, whichever version it was about. Taking it back ends it as wait_expired, which comes here again.
    if (operation.status === 'waiting') { this.updates.finish(operation, 'expired', 'wait_expired'); return; }
    if (this.mine.get(id) !== operation.id) return;
    if (round.open[id] !== operation.id) {
      // An answer after the request had been given up (HostUpdates takes a late report): it is followed again.
      if (id in round.open || operation.targetVersion !== round.version || !running.has(operation.status)) return;
      round.open[id] = operation.id;
      if (!round.proven && (!round.first || round.first === id)) { round.first = id; round.spent = false; this.unsure = null; this.save(); }
    }
    if (operation.status === 'installing') {
      this.began.add(operation.id);
      if (!round.proven && round.first === id && !round.spent) { round.spent = true; this.save(); }
      return;
    }
    const verdict = hostAutoUpdateVerdict(operation, this.began.has(operation.id));
    if (verdict === 'running') return;
    delete round.open[id]; this.began.delete(operation.id);
    this.judge(id, verdict, operation.code);
    this.save(); this.soon();
  }
  judge(id, verdict, code) {
    const round = this.round, first = !round.proven && round.first === id;
    if (verdict === 'done') { if (first) { round.spent = true; this.proofSince = this.now(); } return; }
    if (verdict === 'occupied') { this.usedAt.set(id, this.now()); if (first) { round.first = null; round.spent = false; } return; }
    if (verdict === 'unreached') {
      // Whether its Host began is not known. The desktop waits its idle time again, which gives a late answer its
      // time; the first one stays the first until its Host shows which it was (step).
      this.usedAt.set(id, this.now());
      if (!round.proven) round.misses += 1;
      if ((round.tries[id] ?? 0) < this.tries && (round.proven || round.misses < this.tries)) { if (first) this.unsure = { id, since: this.now() }; return; }
    }
    this.fail(id, code);
  }
  fail(id, code) {
    const round = this.round;
    round.failed.push({ desktopId: id, code: code || '' }); round.strikes += 1;
    if (round.stopped || (round.proven && round.strikes < this.failures)) return;
    round.stopped = true; round.stoppedBy = { desktopId: id, code: code || '' };
    try { this.relay.store.audit('host_auto_update_stopped', 'server', `${id}:${round.version}:${code || '-'}`); } catch { /* Audit I/O cannot fail the stop itself. */ }
  }
  async step() {
    const r = this.relay, u = this.updates, now = this.now();
    // Kept while the switch is off too: turning it on does not take a desktop somebody left a minute ago.
    for (const session of r.sessions.values()) this.usedAt.set(session.desktopId, now);
    // Somebody at the desktop through the Proxmox console uses it as well.
    for (const grant of r.console?.grants?.values() ?? []) if (grant?.desktopId) this.usedAt.set(grant.desktopId, now);
    for (const [id, host] of r.hosts) if (this.hostAt.get(id)?.host !== host) this.hostAt.set(id, { host, since: now });
    for (const [id, seen] of this.hostAt) if (r.hosts.get(id) !== seen.host) this.hostAt.delete(id);
    if (!this.enabled()) return;
    const registered = [...r.store.registeredHostIds()], vms = new Set(r.store.registeredVmTargets().map(row => row.desktopId));
    const { latest, desktops } = await u.views(registered);
    if (!this.enabled()) return;
    const before = JSON.stringify(this.last), adopt = this.adopt; this.adopt = false;
    // Nothing published: nothing to do. A catalogue that names an older Host than the one this round is about (a file
    // that is being replaced, or a server set back): the round stays, until a person turns the switch off and on.
    const behind = !!latest && !!this.round.version && compareReleaseVersions(latest.version, this.round.version) < 0;
    if (!latest || (behind && !adopt)) { this.away.clear(); this.last = latest ? { state: 'behind', version: latest.version } : { state: 'none' }; if (before !== JSON.stringify(this.last)) this.changed(); return; }
    let dirty = false;
    if (this.round.version !== latest.version) { this.round = fresh(latest.version); this.mine.clear(); this.began.clear(); this.unsure = null; this.proofSince = null; dirty = true; }
    const round = this.round;
    const used = id => Math.max(this.usedAt.get(id) ?? this.startedAt, this.hostAt.get(id)?.since ?? now);
    // What is marked as under way and is not: judged now, or no longer this module's.
    for (const [id, operationId] of Object.entries(round.open)) {
      const operation = u.operations.get(id);
      if (operation?.id === operationId) this.observe(operation);
      else { delete round.open[id]; dirty = true; }
    }
    if (!round.proven && round.first && !(round.first in round.open)) {
      const id = round.first, view = desktops[id], seen = this.hostAt.get(id);
      const runs = !!view?.connected && !!view.version && compareReleaseVersions(view.version, latest.version) >= 0;
      // Its request ended without an answer, and its Host runs the version: the request had arrived.
      if (!round.spent && this.unsure?.id === id && runs) { round.spent = true; this.unsure = null; this.proofSince = now; dirty = true; }
      if (round.spent) {
        // The same connection since settleMs (hostAt is kept while the switch is off as well).
        if (runs && seen && now - seen.since >= this.settleMs) { round.proven = true; this.proofSince = null; dirty = true; }
        else if (!round.stopped) { this.proofSince ??= now; if (now - this.proofSince >= this.proofMs) { this.fail(id, 'host_not_returned'); dirty = true; } }
      } else if (this.unsure?.id === id) {
        // Still not known after proofMs: a Host that had the request would have answered by now, and nothing more
        // will be learnt of one that is away. Then a desktop may go first again, this one or another. (By the time
        // alone: somebody connected to that desktop all day does not hold the others.)
        if (now - this.unsure.since >= this.proofMs) { round.first = null; this.unsure = null; dirty = true; }
      // Only asked, and that request is gone (the broker restarted before its installer began): another may go first.
      } else { round.first = null; dirty = true; }
    }
    for (const id of this.usedAt.keys()) if (!desktops[id]) this.usedAt.delete(id);
    const failed = new Set(round.failed.map(item => item.desktopId));
    // The last attempt at this version did not complete there and it was not this module's own (a person's, or one from before
    // a restart of the broker): a person looks at that desktop first.
    const refused = id => { const outcome = u.outcomes.get(id); return !!outcome && outcome.targetVersion === latest.version && outcome.status !== 'completed' && (!this.mine.has(id) || u.operations.get(id)?.id !== this.mine.get(id)); };
    // Still to update and not left to a person (a Host too old to be updated from here is a person's).
    const due = () => [...vms].filter(id => desktops[id]?.newer && desktops[id].supported && !failed.has(id) && !refused(id) && (id in round.open || (round.tries[id] ?? 0) < this.tries));
    const waiting = due().filter(id => !(id in round.open));
    // Sessions are seen every tickMs: one tick more, and the idle time is whole however that fell.
    const ready = waiting.filter(id => desktops[id].available && !desktops[id].sessionActive && !u.busy(id) && now - used(id) >= this.idleMs + this.tickMs)
      .sort((a, b) => used(a) - used(b) || (a < b ? -1 : 1));
    const count = () => Object.keys(round.open).length;
    const room = round.stopped || this.hold() ? 0 : round.proven ? (round.strikes ? 1 : this.parallel) - count() : round.first || count() ? 0 : 1;
    for (const id of ready.slice(0, Math.max(0, room))) {
      if (!this.enabled() || round.stopped) break;
      const previous = u.operations.get(id); let failure = null;
      try { await u.request({ actor: 'server', desktopId: id, version: latest.version, disconnectSessions: false, source: 'auto' }); }
      catch (error) { failure = error; }
      // Whatever the request did after it had made its operation, that operation is this module's to follow.
      const operation = u.operations.get(id);
      if (operation && operation !== previous && operation.source === 'auto') {
        round.tries[id] = (round.tries[id] ?? 0) + 1; dirty = true;
        round.open[id] = operation.id; this.mine.set(id, operation.id);
        if (!round.proven) { round.first = id; round.spent = false; this.unsure = null; this.proofSince = null; }
        // Already ended, or put off: judged now.
        this.observe(operation);
      }
      // A refusal: it changed while this looked (a connection began, the Host left), and the next step looks again.
      if (failure && !(failure instanceof HttpError)) { if (dirty) this.save(); throw failure; }
    }
    if (dirty) this.save();
    this.away = new Set([...vms].filter(id => desktops[id] && !desktops[id].connected && !(id in round.open) && !failed.has(id) && !refused(id) && (round.tries[id] ?? 0) < this.tries));
    // remaining: still to be asked. needsPerson: connected with an older Host and not this module's any more.
    const open = count(), left = due(), remaining = left.filter(id => !(id in round.open)).length, needsPerson = [...vms].filter(id => desktops[id]?.newer).length - left.length;
    const state = round.stopped ? 'stopped' : open ? (round.proven ? 'updating' : 'first') : !round.proven && round.first && round.spent ? 'checking' : remaining ? 'waiting' : 'current';
    this.last = { state, version: latest.version, remaining, needsPerson, updating: open, inUse: left.filter(id => !(id in round.open) && desktops[id].sessionActive).length,
      first: state === 'first' || state === 'checking' ? round.first : null, failed: round.failed.map(item => ({ ...item })), stoppedBy: round.stopped && round.stoppedBy ? { ...round.stoppedBy } : null,
      // Not connected: what their Hosts run is not known until they are.
      offline: [...vms].filter(id => desktops[id] && !desktops[id].connected && !(id in round.open)).length,
      localPcs: registered.filter(id => !vms.has(id) && desktops[id]?.newer).length };
    if (before !== JSON.stringify(this.last)) this.changed();
  }
  changed() { try { this.onChange(); } catch { /* A watcher cannot fail maintenance bookkeeping. */ } }
}
