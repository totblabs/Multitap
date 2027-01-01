import { createHash, randomUUID } from 'node:crypto';
import { HttpError } from './errors.mjs';
import { hostResourcesFreshMs, mergeResources, pcResources } from './host-resources.mjs';
import { readRegisteredInventory } from './vm-relocate.mjs';
import { connectionFailure } from './proxmox-access.mjs';
import { connectionList, connectionOf, connectionStands, desktopConnection, openConnection, sealedConnection, usedConnections } from './proxmox-connections.mjs';

// What an assigned account may ask for its VM, as in Proxmox: 시작, 종료
// (graceful shutdown), 재부팅 and 정지 (stop: immediate power-off; an
// assigned account may ask for it too, not only an administrator).
// Reset, suspend and any
// other Proxmox action stay refused for everyone.
//
// power-cycle-v1 (2026-12-19). Proxmox restarts a VM by asking Windows to shut
// down and starting it again; a Windows that takes no request stays as it is
// and the task ends "VM quit/powerdown failed" after a minute. For a desktop
// the state machine calls frozen (vm-state.mjs, windows_not_responding) the
// client asks for 'power-cycle' instead, after saying that the power may be
// cut: the same reboot first, and only when Proxmox reports exactly that
// failure, stop and then start. It stays one task of the action 'reboot' for
// everyone who follows it; which step it is at is read from its Proxmox task,
// so a VM this server stopped is started again also after a server restart
// (http.mjs follows the tasks that were under way).
//
// The power is cut only while Windows shows no life: its Host and its guest
// agent do not answer and it writes nothing to its disks. One that is only slow
// to shut down, for instance while it installs updates, gets the rest of
// cycleMs to turn itself off and is then started; after that the restart fails.
//
// late-start-v1 (2026-12-20). A restart that failed because Windows did not shut
// down in time leaves the request to shut down with Windows: it may still turn
// itself off, minutes later (updates, a program that held the shutdown up, a
// Windows that thawed), and Proxmox then leaves the VM off. A restart was asked
// for, so it is started once when it is seen off within lateMs, unless anyone
// has asked Multitap for its power since. Proxmox shows this integration its own
// tasks only, not who turned a VM off, so there are two bounds. A Windows that
// turns itself off was at work until then (it wrote to its disks or its Host was
// connected in the last lateAliveMs); one that hung and is off was stopped by a
// person, and stays off. And once its Host has been back for lateBackMs, what
// turns it off is somebody in Windows. The list is kept across a restart of this
// server, and holds the VMs whose start after our own power cut failed as well.
//
// proxmox-silent-v1 (2027-01-01). Proxmox can stop answering (its web service,
// the node) after it took an action, and the task then stayed under way for as
// long as it was silent. Two things are told apart since:
//   holds    the desktop takes no stream: what was sent may still turn it off. A
//            start or a restart ends that with the Windows that came of it: the
//            connected Host says that its Windows began after the action was sent
//            (uptimeSeconds). That a Host dialled again is not enough, its line can
//            be cut for a moment while Windows is still to go down. A shutdown and a
//            forced stop hold whatever a Host says, and so does our own power cut.
//   active   no second action reaches the VM: until Proxmox says how the task ended,
//            or has said nothing about it for silentMs. Then the result is unknown.
// The limit is as long as a power cycle tries its next step. By then nothing more
// comes of a task on a node that works: Proxmox gives Windows a minute to shut down
// (or the VM's own "startup" time) and a forced stop less, and this server cuts no
// power later than that. What is left is a node that stood still with the task
// in the middle and turns the VM off when it goes on. So a task given up is asked
// about for as long as it is the desktop's last one, with every round of startLate
// and before any other action: one that Proxmox still calls running holds the
// desktop again, and one that has ended gets its true result and its next step.
// Times are taken from a clock nobody sets (steady).
//
// proxmox-connections-v1 (2027-01-01). Every Proxmox server this broker knows is
// read for itself: its own round, cache, samples and limits, so that one that
// does not answer takes neither the time nor the seats of another. A desktop is
// asked about, and switched, only where its row says it is (pve_conn).
//   dead     its last round reached not one of its VMs. Nobody waits for it then:
//            a view shows what is known, a power action says at once that it
//            cannot be done. It is asked one cheap question every askMs while
//            somebody looks, and its first answer starts a whole round.
// With a single connection there is nobody to hold up, and it is never called
// dead: it is read and waited for as it always was.
//
// proxmox-pulse-v1 (2027-01-02). A connection none of whose VMs is registered
// has nothing to read, so nothing was asked of it at all, and its page went on
// saying what the last check had found. It is asked the same cheap question
// every pulseMs while somebody looks, and nobody waits for the answer.
const actions = new Set(['start', 'shutdown', 'reboot', 'stop']);
// How a start ended that the graphics card gave no share (a virtual GPU): instead of Proxmox's own words, which only say that QEMU ended.
// Either Proxmox finds no free share of that kind, or the card's driver refuses the one Proxmox made because its memory is all given out.
const cardRefused = 'graphics_card_refused';
const cardRefusal = /\/mdev\/devices\/\S+.*error getting device|has no available instances of/i;
const taskTypes = { start:['qmstart','hastart'], shutdown:['qmshutdown','hastop'], reboot:['qmreboot'], stop:['qmstop','hastop'] };
const notShutDown = /^VM quit\/powerdown failed/;
const validTask = (node, task, vmid, action) => {
  if (typeof node !== 'string' || !/^[A-Za-z0-9_.-]+$/.test(node) || typeof task !== 'string' || !/^UPID:[A-Za-z0-9_.:@!-]+:$/.test(task) || task.length > 400) return false;
  const parts = task.split(':');
  return parts.length === 9 && parts[1] === node && parts[6] === String(vmid) && !!taskTypes[action]?.includes(parts[5]);
};
const stamp = value => createHash('sha256').update(value).digest('hex');
const iso = value => value == null ? null : new Date(value).toISOString();
// What Proxmox says about a task, when it says something that can be read.
const answered = result => {
  if (!result || !['running','stopped'].includes(result.status) || (result.status === 'stopped' && typeof result.exitStatus !== 'string')) throw new HttpError(502, 'proxmox_invalid_response');
  return result;
};
// The same VM: its Proxmox, node, number and identity.
const samePlace = (a, b) => !!a && !!b && ['pve_conn', 'pve_node', 'pve_vmid', 'pve_machine_uuid'].every(key => a[key] === b[key]);
const taskType = row => row.pve_task?.split(':')[5];
// A Host says its uptime in whole seconds, and that took a moment to come.
const uptimeSlackMs = 2000;
// A task is asked about at least every ten seconds. Within this time of an answer Proxmox's word counts, not the Host's.
const answeringMs = 20000;
const safeError = error => error instanceof HttpError && /^proxmox_[a-z_]+$/.test(error.code) ? error.code : 'proxmox_unreachable';
// The state a finished, successful action leaves the VM in. Proxmox ends a
// reboot's task when the VM has stopped and starts it a moment later.
const resultState = { start: 'running', shutdown: 'stopped', stop: 'stopped', reboot: 'running' };
const maxUptimeSeconds = 100 * 366 * 86400;
// Desktops whose restart failed and that may still turn off or are off:
// { desktop id: { task, since, off, back, conn } } (off: null, or 'asked' when a power
// cut was asked for and not answered, or 'off'; conn: the connection it was in).
export const lateStartSetting = 'vm_late_start';
// Waits for the work, but no longer than ms; the work goes on after that.
export async function atMost(ms, work) {
  let timer;
  const limit = new Promise(resolve => { timer = setTimeout(resolve, ms); timer.unref?.(); });
  try { await Promise.race([work, limit]); } finally { clearTimeout(timer); }
}
export class PowerControl {
  // settleMs: Proxmox's cluster resource list (pvestatd, ~10 s cycle) shows a
  // VM's new state only some seconds after its start/shutdown task finished.
  // relocation (vm-relocate.mjs): a registered VM that is not where it was
  // registered is looked up by its UUID. The refresh waits relocationWaitMs
  // for that (a move to another node is one listing and one config read); a
  // longer lookup still updates the row and the next refresh reads it.
  // answerMs: how long an answer that only shows the power state waits for a
  // read (refreshSoon); submitMs: how long a power action does, which needs one.
  // cycleMs: how long a power cycle keeps trying its next step (a start counts
  // from its first try, so a late cut never leaves the VM off). quietMs,
  // quietBytes: a Windows that wrote less than this in that time writes nothing.
  // startMs: a VM this server stopped longer ago than this is left as it is.
  // blindMs: how long a Windows whose disk writes Proxmox does not tell is given.
  // lateMs, lateBackMs, lateAliveMs, lateEveryMs: late-start-v1, see above.
  // silentMs: how long Proxmox may say nothing about a task; steady: the clock for it. proxmox-silent-v1, see above.
  // proxmox-connections-v1, see above. askMs: how often a dead Proxmox is asked whether it answers again; knownMs: how long it counts as
  // dead without having been asked (longer than two questions are apart, each of which waits for its answer); hushMs: after how long
  // without any answer at all a round over one of several is broken off (it asks four VMs at a time, and each of those waits 8 s).
  // configMs: how often a round asks again whether every VM still is the machine that was registered, and what it is called; the
  // rounds in between ask only for its state. An action asks both itself (proxmox.mjs, power).
  constructor({ store, vault, proxmox, cacheMs = 2000, settleMs = 20000, now = Date.now, mutationGuard = () => {}, relocation = null, relocationWaitMs = 3000, answerMs = 3000, submitMs = 10000, cycleMs = 300000, quietMs = 20000, quietBytes = 1048576, startMs = 3600000, blindMs = 240000, lateMs = 1800000, lateBackMs = 300000, lateAliveMs = 60000, lateEveryMs = 10000, configMs = 45000, askMs = 5000, knownMs = 20000, hushMs = 9000, pulseMs = 10000, silentMs = cycleMs, steady = () => performance.now() }) {
    this.store = store; this.vault = vault; this.proxmox = proxmox; this.cacheMs = cacheMs; this.settleMs = settleMs; this.now = now; this.mutationGuard = mutationGuard;
    this.relocation = relocation; this.relocationWaitMs = relocationWaitMs; this.answerMs = answerMs; this.submitMs = submitMs; this.cycleMs = cycleMs; this.quietMs = quietMs; this.quietBytes = quietBytes; this.startMs = startMs;
    this.cycles = new Set(); // ids of power tasks whose account agreed to a power cut
    this.lateMs = lateMs; this.lateBackMs = lateBackMs; this.lateAliveMs = lateAliveMs; this.lateEveryMs = lateEveryMs; this.blindMs = blindMs;
    this.askMs = askMs; this.knownMs = knownMs; this.hushMs = hushMs; this.pulseMs = pulseMs; this.configMs = configMs;
    this.reads = new Map(); // number of a connection -> what is known of its Proxmox (reading)
    this.polls = new Map(); this.mutations = new Map(); // id of a task -> { n, work }; number of a connection -> its power actions under way
    this.late = new Map(); this.lateBusy = new Set(); this.restoreLate();
    this.silentMs = silentMs; this.steady = steady; this.began = steady();
    this.tracks = new Map(); // id of a task -> { sent, heard, before, back, seen } (track)
    this.givenUp = new Map(); this.asks = new Map(); this.restoreGivenUp(); // desktop id -> the task whose result Proxmox still owes; the questions under way
    this.starts = new Map(); // id of such a task -> when this process first tried to start its VM again
    this.asked = new Set(); // ids of such tasks whose power cut was sent to Proxmox and not answered
    this.forced = new Set(); // ids of such tasks whose power cut is in the audit log
    this.writes = new Map(); // id of such a task -> { at, bytes }: the last reading of what the guest wrote
    this.hostBack = () => false; // desktop id -> its Host is connected again (http.mjs wires the relay)
    this.agentUp = () => false; // desktop id -> its guest agent answers (http.mjs wires the state machine)
    this.hostAnswers = async () => false; // desktop id -> its Host has just answered a question (http.mjs wires the relay)
    this.consoleOpen = () => false; // number of a connection -> one of its desktops has a Console open (http.mjs wires the relay)
    this.hostReport = () => null; // desktop id -> fresh Host-measured resources (http.mjs wires the relay)
  }
  // --- proxmox-connections-v1 ---------------------------------------------------
  // The settings of a connection, { n, revision, value }; throws when it is not there, switched off or cannot be opened.
  config(n) { return openConnection(this, n); }
  current({ n, revision }) { if (!connectionStands(this.store, n, revision)) throw new HttpError(409, 'proxmox_settings_changed'); }
  // The settings as they are stored, of a connection that is used now.
  sealed(n) { return connectionOf(this.store, n)?.off === false ? sealedConnection(this.store, n) : undefined; }
  // round: the one under way, since: when it began, took: how long the last one did. error: why the last one ended without a result,
  // failure: why it reached none of the VMs. answers: Proxmox itself answered the last question although its VMs could not be read.
  // configsAt, configsRevision: the last round that asked for both state and configuration. resources: by desktop id.
  reading(n) {
    let read = this.reads.get(n);
    if (!read) this.reads.set(n, read = { round: null, since: 0, took: 0, attemptAt: null, revision: null, targets: null, error: null, failure: null, outdated: 0,
      configsAt: null, configsRevision: null, resources: new Map(), resourcesRevision: null, asking: null, askedAt: null, askSince: 0, knownAt: null, answers: false, pulsing: false, pulsedAt: null, pulse: null });
    return read;
  }
  // Other settings, or none any more: what was read with the old ones says nothing. What is under way finds that out by itself (current).
  forgetConnection(n) { this.reads.delete(n); }
  dead(n) {
    const read = this.reads.get(n);
    return !!read?.failure && usedConnections(this.store).length > 1 && read.revision === this.sealed(n);
  }
  // A dead one that does not answer at all: a request to it would only wait.
  mute(n) { return this.reads.get(n)?.failure === 'proxmox_unreachable' && this.dead(n); }
  // With nobody looking, what is known of a Proxmox can be hours old: then it is asked first and that is waited for, as after a start
  // of this server.
  lately(n) { return this.ago(this.reads.get(n)?.knownAt) < this.knownMs; }
  // Why nobody has to wait for an answer of this Proxmox now, or null.
  down(n) { return this.dead(n) && this.lately(n) ? this.connectionError(n) : null; }
  async stillDead(n, { waitMs = this.answerMs, maxAgeMs } = {}) {
    if (!this.dead(n)) return false;
    const asked = this.ask(n, maxAgeMs), left = waitMs - (performance.now() - this.reading(n).askSince);
    if (!this.lately(n) && left > 0) await atMost(left, asked);
    return this.dead(n);
  }
  // The question to a dead one. Ends when its answer, and the round that follows it, is there; at once when it is not time yet.
  ask(n, maxAgeMs = 0) {
    const read = this.reading(n);
    if (!read.asking && !read.round && this.ago(read.askedAt) >= Math.max(maxAgeMs, this.askMs)) {
      read.askedAt = this.now(); read.askSince = performance.now();
      read.asking = this.question(n, read).catch(() => {}).finally(() => { read.asking = null; });
    }
    return read.asking ?? Promise.resolve();
  }
  async question(n, read) {
    let code = null;
    try { const config = this.config(n); if (typeof this.proxmox.call === 'function') await this.proxmox.call(config.value, '/version'); }
    catch (error) { code = safeError(error); }
    if (this.reads.get(n) !== read || !this.dead(n)) return;
    // Its last desktop is gone: no VM says any more how it is, so this answer does (pulse).
    if (!this.store.registeredVmTargets(n).length) this.heard(n, read, code);
    read.knownAt = this.now(); read.answers = code === null;
    // Nothing new: the VMs are as they were after the last round, and that counts as another one in which none was answered about.
    if (code !== null && code === read.failure) this.store.noteVmRound(n, [{ powerError: code }]);
    else await this.refreshConnection(n, { maxAgeMs: 0 });
  }
  // proxmox-pulse-v1, see above.
  pulse(n, read, revision) {
    if (revision === undefined || read.pulsing || typeof this.proxmox.call !== 'function' || this.ago(read.pulsedAt) < this.pulseMs) return;
    read.pulsing = true; read.pulsedAt = this.now();
    (async () => {
      let code = null;
      try { await this.proxmox.call(this.config(n).value, '/version'); } catch (error) { code = safeError(error); }
      read.pulsing = false;
      if (this.reads.get(n) !== read || this.sealed(n) !== revision) return; // other settings meanwhile, or none
      this.heard(n, read, code);
    })().catch(() => {}); // the server was stopped meanwhile
  }
  // A single question without an answer is forgotten when nobody looked for a minute; the next one would not be the second in a row.
  heard(n, read, code) {
    const last = this.pulseOf(n), again = code !== null && last && last.code !== null && (last.before !== null || this.ago(last.at) < 60000);
    read.pulse = { at: this.now(), revision: this.sealed(n), code, before: again ? last.at : null };
  }
  // What came of it: { at, code, before }, code null when Proxmox answered, before: when it had not answered the last time either. Null: never asked,
  // and it was not silent either when its last desktop went.
  pulseOf(n) {
    const read = this.reads.get(n);
    if (read?.pulse && read.pulse.revision === this.sealed(n)) return read.pulse;
    return this.mute(n) ? { at: read.knownAt, code: read.failure, before: read.knownAt } : null;
  }
  // Why nothing of this connection's VMs can be told, or null: it is not used, or its last round ended without a result.
  roundError(n) { return this.sealed(n) ? this.reads.get(n)?.error ?? null : 'proxmox_not_configured'; }
  // The same, and a round that reached not one of them.
  connectionError(n) { return this.roundError(n) ?? this.reads.get(n)?.failure ?? null; }
  // Whether something is under way there that other settings, or none, would cut off.
  connectionBusy(n) {
    const ours = id => desktopConnection(this.store, id) === n;
    return (this.mutations.get(n) ?? 0) > 0 || this.consoleOpen(n) || this.store.db.prepare('SELECT desktop_id FROM power_tasks WHERE active=1').all().some(row => ours(row.desktop_id) && this.holds(row.desktop_id)) ||
      (!this.dead(n) && [...this.late].some(([id, entry]) => entry.off !== null && ours(id)));
  }
  // How long ago something was. A time that lies ahead was written before the server's clock was set back: as long ago as can be, or
  // what it holds would stay held until the clock is there again.
  ago(at) { const ms = this.now() - (at ?? NaN); return ms >= 0 ? ms : Infinity; }
  // All connections that are used, side by side. A dead one is only asked its question, and not waited for.
  refresh({ maxAgeMs = this.cacheMs } = {}) {
    const used = usedConnections(this.store);
    if (used.length === 1) return this.refreshConnection(used[0].n, { maxAgeMs });
    return Promise.all(used.map(({ n }) => this.dead(n) ? void this.ask(n, maxAgeMs) : this.refreshConnection(n, { maxAgeMs }))).then(() => {});
  }
  // Registration owns the list. Poll only those exact node/VM/UUID bindings;
  // a different registration invalidates the shared observation cache.
  async refreshConnection(n, { maxAgeMs = this.cacheMs } = {}) {
    const read = this.reading(n), revision = this.sealed(n);
    let targets = this.store.registeredVmTargets(n), targetStamp = JSON.stringify(targets);
    if (!targets.length) this.pulse(n, read, revision);
    // (One that has just found out that nothing there answers is not repeated for everybody who waited for it.)
    if (read.round) { await read.round; return this.dead(n) ? undefined : this.refreshConnection(n, { maxAgeMs }); }
    if (read.revision === revision && read.targets === targetStamp && this.ago(read.attemptAt) < maxAgeMs) return;
    read.since = performance.now();
    read.round = (async () => {
      const outdated = read.outdated, began = this.now(), known = read.configsRevision === revision && this.ago(read.configsAt) < this.configMs;
      if (read.revision !== revision) read.failure = null;
      read.revision = revision; read.targets = targetStamp;
      let hush = null;
      try {
        const config = this.config(n);
        hush = this.hush(config.value, read.since);
        const inventory = await readRegisteredInventory({ proxmox: this.proxmox, relocation: this.relocation, store: this.store, conn: n, config: config.value, revision: config.revision, targets, enrich: false, waitMs: this.relocationWaitMs, known, ...(hush ? { signal: hush.signal } : {}) });
        if (!known) { read.configsAt = began; read.configsRevision = revision; }
        const vms = inventory.vms;
        // A desktop followed its VM to a new place: these are its targets now.
        if (inventory.targets !== targets) { targets = inventory.targets; targetStamp = JSON.stringify(targets); read.targets = targetStamp; }
        this.current(config);
        const seen = new Set();
        const expected = new Map(targets.map(target => [target.vmid, target]));
        if (!Array.isArray(vms) || vms.length !== targets.length || vms.some(vm => !vm || !Number.isSafeInteger(vm.vmid) || !expected.has(vm.vmid) || vm.node !== expected.get(vm.vmid).node || !['running','stopped','unknown'].includes(vm.status) || seen.has(vm.vmid) || !seen.add(vm.vmid) || (vm.powerError !== undefined && (typeof vm.powerError !== 'string' || !/^proxmox_[a-z_]+$/.test(vm.powerError))))) throw new HttpError(502, 'proxmox_invalid_response');
        const now = this.now();
        this.store.transaction(() => {
          this.current(config);
          if (JSON.stringify(this.store.registeredVmTargets(n)) !== targetStamp) throw new HttpError(409, 'proxmox_targets_changed');
          const update = this.store.db.prepare("UPDATE desktops SET pve_power_status=?,pve_power_checked_at=?,pve_power_error=? WHERE id=? AND kind='vm' AND pve_conn=? AND pve_vmid=? AND pve_node=?");
          for (const vm of vms) {
            const target = expected.get(vm.vmid);
            if (this.store.observeRegisteredVmAvailability(target, vm) === false) throw new HttpError(409, 'proxmox_targets_changed');
            update.run(vm.status, now, vm.powerError ?? null, target.desktopId, n, vm.vmid, vm.node);
            // The same config read says whether the QEMU guest agent option is on.
            if (!vm.powerError && typeof vm.qemuAgent === 'boolean') this.store.qemuAgentOption?.set(target.desktopId, vm.qemuAgent);
            else this.store.qemuAgentOption?.delete(target.desktopId);
          }
          if (vms.some(vm => Object.hasOwn(vm, 'tags') || Object.hasOwn(vm, 'pool'))) this.store.applyOrganization(n, vms.filter(vm => !vm.powerError));
        });
        this.store.noteVmRound(n, vms);
        // Keep an earlier failed target's sample as stale, never as a new
        // measurement. Different installation settings never share samples.
        const whole = (value, max = Number.MAX_SAFE_INTEGER) => Number.isSafeInteger(value) && value > 0 && value <= max ? value : null;
        const running = vm => vm.status === 'running';
        const ids = new Set(targets.map(target => target.desktopId));
        const resources = read.resourcesRevision === config.revision ? new Map([...read.resources].filter(([id]) => ids.has(id))) : new Map();
        for (const vm of vms) {
          if (vm.powerError) continue;
          resources.set(expected.get(vm.vmid).desktopId, {
          source: 'proxmox', checkedAt: iso(now),
          cpuUsagePercent: running(vm) && typeof vm.cpuUsage === 'number' && Number.isFinite(vm.cpuUsage) && vm.cpuUsage >= 0 && vm.cpuUsage <= 1 ? vm.cpuUsage * 100 : null,
          vcpus: whole(vm.vcpus, 4096),
          memoryUsedBytes: running(vm) && Number.isSafeInteger(vm.memoryUsedBytes) && vm.memoryUsedBytes >= 0 ? vm.memoryUsedBytes : null,
          memoryTotalBytes: whole(vm.memoryBytes),
          // Seconds since the VM was started (Proxmox `uptime`), only while
          // it runs; anything outside 0..100 years is not a measurement.
          uptimeSeconds: running(vm) && Number.isSafeInteger(vm.uptimeSeconds) && vm.uptimeSeconds >= 0 && vm.uptimeSeconds <= maxUptimeSeconds ? vm.uptimeSeconds : null,
          });
        }
        read.resources = resources;
        read.resourcesRevision = config.revision;
        read.error = null;
        // A VM that Proxmox itself knows nothing of says nothing about Proxmox, once Proxmox has answered for itself.
        read.failure = connectionFailure(vms, read.answers ? { answered: true, access: { audit: 'all' } } : {});
        if (vms.some(vm => !vm.powerError)) read.answers = false; // (its VMs say it from now on)
      } catch (error) { read.error = safeError(error); read.failure = ['proxmox_unreachable', 'proxmox_invalid_response'].includes(read.error) ? read.error : null; }
      finally { hush?.end(); }
      // Counted from its end: a read that took longer than the cache time still
      // answers everyone who waited for it. One that began before a power task
      // ended does not show that task's result (poll).
      read.attemptAt = read.outdated === outdated ? this.now() : null;
      read.knownAt = this.now(); read.took = performance.now() - read.since;
    })();
    try { await read.round; } finally { read.round = null; }
  }
  // Ends a round when its Proxmox has said nothing at all for hushMs. Only among several: a single one is read to the end as it always was.
  hush(config, since) {
    const health = this.proxmox.health;
    if (typeof health?.answeredAt !== 'function' || usedConnections(this.store).length < 2) return null;
    const stop = new AbortController(), timer = setInterval(() => { if (performance.now() - Math.max(since, health.answeredAt(config)) >= this.hushMs) stop.abort(); }, Math.max(20, this.hushMs / 20));
    timer.unref?.();
    return { signal: stop.signal, end: () => clearInterval(timer) };
  }
  // A Proxmox that does not answer holds a read for 8 s and more per four VMs.
  // Connecting and streaming need none of it, so an answer that only shows the
  // power state waits this long, counted from the start of the read: later
  // readers of the same read are not held again. The read goes on behind it,
  // and the state it has not replaced yet is shown as stale.
  async connectionSoon(n, { waitMs = this.answerMs, ...options } = {}) {
    if (this.dead(n) && await this.stillDead(n, { waitMs, maxAgeMs: options.maxAgeMs })) return;
    const read = this.refreshConnection(n, options), { round, since } = this.reading(n);
    if (!round) return read;
    const left = waitMs - (performance.now() - since);
    if (left <= 0) { read.catch(() => {}); return; }
    await atMost(left, read);
  }
  // The same for a view over every desktop. Each Proxmox is waited for by itself, and one of several that took longer than that the last
  // time not at all: the desktops of the others are not late because of it.
  async refreshSoon({ waitMs = this.answerMs, ...options } = {}) {
    const used = usedConnections(this.store);
    await Promise.all(used.map(({ n }) => this.connectionSoon(n, { waitMs: used.length > 1 && this.reading(n).took > this.answerMs && this.lately(n) ? 0 : waitMs, ...options })));
  }
  taskPublic(row) {
    // The Windows it was for is there: whoever follows it need not wait until Proxmox says so too.
    const back = row?.active === 1 && this.returned(row);
    return row ? { id: row.id, desktopId: row.desktop_id, action: row.action, status: back ? 'stopped' : row.status,
      exitStatus: back ? 'OK' : row.exit_status, submittedAt: iso(row.submitted_at), checkedAt: iso(row.checked_at) } : null;
  }
  active(id) { return this.store.db.prepare('SELECT * FROM power_tasks WHERE desktop_id=? AND active=1').get(id); }
  // --- proxmox-silent-v1 ------------------------------------------------------
  // sent: when the last action of this task went out; heard: when Proxmox last said something about it, or when it went out;
  // before: how long the Windows had run that a restart went to; back: its next Windows was seen; seen: a Windows after our own power cut. A task from before this server was
  // started counts from that start: how long it is since then only a clock could tell that somebody may have set.
  track(row) {
    let value = this.tracks.get(row.id);
    if (!value) this.tracks.set(row.id, value = { sent: this.began, heard: this.began, before: null, back: false });
    return value;
  }
  sending(id, desktopId, action) {
    const at = this.steady(), uptime = action === 'reboot' ? this.hostReport(desktopId)?.uptimeSeconds : undefined;
    this.tracks.set(id, { sent: at, heard: at, before: Number.isFinite(uptime) ? uptime * 1000 : null, back: false });
  }
  // Our own power cut (power-cycle-v1) was the last thing sent, whether or not its answer came.
  cutting(row) { return row.action === 'reboot' && (this.asked.has(row.id) || taskTypes.stop.includes(taskType(row))); }
  // Whether the Windows that a start or a restart was for is there. A VM that stood still and goes on has a Windows that says too little
  // of its time, so after a restart it must also have run for less than the one before. A Host too old to say how long, and a Windows
  // that began in the same seconds, prove nothing: the task holds until Proxmox answers or the limit ends it.
  returned(row) {
    if (!['start', 'reboot'].includes(row.action) || this.cutting(row)) return false;
    const track = this.track(row);
    if (track.back) return true;
    // A restart that Proxmox still calls running may yet turn off the Windows that somebody restarted from the inside meanwhile.
    if (row.action === 'reboot' && this.steady() - track.heard < answeringMs) return false;
    if (!this.newWindows(row, track)) return false;
    track.back = true;
    this.cycles.delete(row.id); // Whatever Proxmox says later: this Windows is not the one whose power was to be cut.
    return true;
  }
  // The Host tells of a Windows that began after the last action of this task went out.
  newWindows(row, track) {
    const report = this.hostReport(row.desktop_id);
    if (!Number.isFinite(report?.uptimeSeconds)) return false;
    const uptime = report.uptimeSeconds * 1000, age = this.now() - report.at;
    if (track.before !== null && uptime >= track.before) return false;
    return this.steady() - track.sent - (age >= 0 && age < hostResourcesFreshMs ? age : hostResourcesFreshMs) - uptime > uptimeSlackMs;
  }
  // Whether an action may still turn this desktop off, or turns it on just now: no stream starts then, and none outlives its Host.
  holds(id) { const row = this.active(id); return !!row && !this.returned(row); }
  // Proxmox did not say how a task is.
  unanswered(row, error) {
    // The node that ran the task does not answer, and the desktop has
    // since followed its VM to another node (high availability after
    // that node failed): the task can no longer change this VM. It
    // ends unknown instead of holding the desktop until the old node
    // returns. While the VM is still registered there, it holds.
    const node = this.store.db.prepare("SELECT pve_node FROM desktops WHERE id=? AND kind='vm'").get(row.desktop_id)?.pve_node;
    const moved = node !== row.pve_node, over = moved || error?.noTask === true;
    if (!over && this.steady() - this.track(row).heard < this.silentMs) throw error;
    // Its Windows is there: that is its result, and as old as what Proxmox last said, so that no view waits for the VM to get there.
    if (this.returned(row)) this.store.db.prepare("UPDATE power_tasks SET status='stopped',active=0,exit_status='OK' WHERE id=? AND active=1").run(row.id);
    else {
      this.store.db.prepare("UPDATE power_tasks SET status='unknown',active=0,checked_at=? WHERE id=? AND active=1").run(this.now(), row.id);
      // Nobody's power is cut minutes after that was agreed to.
      if (!over) { this.cycles.delete(row.id); this.givenUp.set(row.desktop_id, row.id); return; }
      if (!moved) this.lost(row);
    }
    this.forget(row.id);
  }
  // How our own power cut ended will never be known. The VM is started again if it is seen off.
  lost(row) { if (this.cutting(row) && !this.tracks.get(row.id)?.seen && this.now() - row.submitted_at < this.startMs) this.expectLate(row, this.asked.has(row.id) ? 'asked' : 'off'); }
  // The tasks of the last day that ended without a result, when this server starts.
  restoreGivenUp() {
    for (const row of this.store.db.prepare("SELECT id,desktop_id FROM power_tasks WHERE active=0 AND status='unknown' AND pve_task IS NOT NULL AND submitted_at>?").all(this.now() - 86400000)) if (this.owed(row.id)) this.givenUp.set(row.desktop_id, row.id);
  }
  // A task given up, while it still is the last one of its desktop, the VM is on the node that ran it, and the desktop is the same VM
  // (a desktop can follow its machine to another number: desktop-kind-v1).
  owed(id) { const row = this.store.db.prepare("SELECT t.*,d.pve_vmid vmid FROM power_tasks t JOIN desktops d ON d.id=t.desktop_id AND d.kind='vm' AND d.pve_node=t.pve_node WHERE t.id=? AND t.active=0 AND t.status='unknown' AND NOT EXISTS (SELECT 1 FROM power_tasks n WHERE n.desktop_id=t.desktop_id AND n.rowid>t.rowid)").get(id); return row && row.pve_task?.split(':')[6] === String(row.vmid) ? row : undefined; }
  // Asks about a task given up. False: nobody answered.
  askAgain(desktopId) {
    const id = this.givenUp.get(desktopId);
    if (id === undefined) return true;
    if (!this.asks.has(id)) this.asks.set(id, this.again(desktopId, id).finally(() => this.asks.delete(id)));
    return this.asks.get(id);
  }
  async again(desktopId, id) {
    const over = row => { if (this.givenUp.get(desktopId) === id) this.givenUp.delete(desktopId); if (row) this.lost(row); this.forget(id); return true; };
    const row = this.owed(id), n = desktopConnection(this.store, desktopId);
    // Its desktop is in another Proxmox now: nothing of this task is still to come there.
    if (row && this.elsewhere(row, n)) return over(null);
    let config = null;
    try { if (row) config = this.config(n); } catch { return false; } // not used just now, or its settings cannot be opened
    // Somebody has turned the VM on since our own power cut: if it is off when Proxmox is back, it was turned off again, and stays off.
    if (row && this.cutting(row) && this.newWindows(row, this.track(row))) this.track(row).seen = true;
    if (!row || stamp(config.revision) !== row.config_stamp) return over(row);
    if (this.mute(n)) return false;
    let answer;
    try { answer = answered(await this.proxmox.task(config.value, row.pve_node, row.pve_task)); }
    catch (error) { return error?.noTask === true ? over(row) : !(error?.code === 'proxmox_unreachable' || error?.proxmoxStatus >= 595); } // 595 and above: the node behind the one that was asked
    if (!this.owed(id)) return over(null);
    this.store.db.prepare("UPDATE power_tasks SET status='running',active=1 WHERE id=?").run(id);
    this.givenUp.delete(desktopId);
    await this.poll(this.active(desktopId), answer);
    // It ended at some time before this answer: no view waits for the VM to get there (settling).
    this.store.db.prepare('UPDATE power_tasks SET checked_at=? WHERE id=? AND active=0').run(row.checked_at, id);
    return true;
  }
  // Whether this task ran in another connection than n.
  elsewhere(row, n) { return connectionList(this.store).some(other => other.n !== n && stamp(sealedConnection(this.store, other.n)) === row.config_stamp); }
  // For whoever follows a task: waits no longer for Proxmox than any other view, and one that does not answer leaves the task as it was
  // last known. That is no failure of the request: the app goes on asking, and says in the end that the result is not known.
  async follow(row) {
    if (!row?.active || this.returned(row)) return;
    await atMost(this.answerMs, this.poll(row).catch(error => { if (!['proxmox_unreachable', 'proxmox_request_failed', 'power_busy'].includes(error?.code)) throw error; }));
  }
  // A successful start/shutdown (any account) whose result the power snapshot
  // does not show yet: the VM's state is still changing. Deciding another
  // action on that stale snapshot submitted a second start to a running VM
  // ("VM <id> already running" -> power_task_failed in client diagnostics).
  settling(id, power) {
    const last = this.store.db.prepare('SELECT action,status,exit_status,checked_at FROM power_tasks WHERE desktop_id=? AND active=0 ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get(id);
    const expected = last && resultState[last.action];
    return !!expected && last.status === 'stopped' && last.exit_status === 'OK' && this.ago(last.checked_at) < this.settleMs && power.state !== expected;
  }
  // Any account's tasks for the VM: the one in flight, until its Windows is there, and the last finished.
  taskState(id) {
    const last = this.store.db.prepare("SELECT action,status,exit_status,checked_at FROM power_tasks WHERE desktop_id=? AND active=0 AND status<>'superseded' ORDER BY submitted_at DESC,rowid DESC LIMIT 1").get(id);
    const active = this.active(id);
    return { active: active && !this.returned(active) ? active : null, last: last ?? null };
  }
  // The action that turns a VM on again which is off just now, or null: it stays off. Proxmox ends a restart's task at the shutdown and
  // starts the VM after it, a start is over before the VM says that it runs (settleMs, as vm-state.mjs reads it), and a restart that
  // Windows was too slow for is finished by this server (late-start-v1).
  returning(id) {
    const { active, last } = this.taskState(id), task = active ?? last;
    if (['start', 'reboot'].includes(task?.action) && (active || (last.status === 'stopped' && last.exit_status === 'OK' && last.checked_at !== null && this.now() - last.checked_at < this.settleMs))) return task.action;
    return !active && this.late.has(id) ? 'reboot' : null;
  }
  // The live status of this one VM (a single Proxmox call, no inventory),
  // written to the same power record the inventory sync keeps. Null when the
  // adapter has no per-VM status or the VM is unknown.
  async probe(id) {
    if (typeof this.proxmox.vmStatus !== 'function') return null;
    const target = this.store.registeredVmTargets().find(value => value.desktopId === id);
    if (!target) return null;
    const config = this.config(target.conn);
    if (this.mute(target.conn)) throw new HttpError(502, 'proxmox_unreachable');
    const live = await this.proxmox.vmStatus(config.value, target.node, target.vmid);
    this.current(config);
    if (JSON.stringify(this.store.registeredVmTargets().find(value => value.desktopId === id)) !== JSON.stringify(target)) throw new HttpError(409, 'proxmox_targets_changed');
    if (!['running', 'stopped'].includes(live.status)) return null;
    const before = this.store.db.prepare('SELECT pve_power_status FROM desktops WHERE id=?').get(id)?.pve_power_status;
    this.store.db.prepare("UPDATE desktops SET pve_power_status=?,pve_power_checked_at=?,pve_power_error=NULL WHERE id=? AND kind='vm'").run(live.status, this.now(), id);
    return { state: live.status, paused: live.paused, uptimeSeconds: live.uptimeSeconds, diskWriteBytes: live.diskWriteBytes, changed: before !== live.status, conn: target.conn, node: target.node, vmid: target.vmid };
  }
  latest(id, actor) { return this.store.db.prepare('SELECT * FROM power_tasks WHERE desktop_id=? AND user_id=? ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get(id, actor); }
  supersedable(row, desktop, actor) {
    const revision = this.sealed(row && desktopConnection(this.store, row.desktop_id));
    return !!row && row.active === 1 && row.user_id === actor && row.action === 'shutdown' &&
      ['submitted','running'].includes(row.status) && !!revision && stamp(revision) === row.config_stamp &&
      validTask(row.pve_node, row.pve_task, desktop.pve_vmid, 'shutdown') && row.pve_task.split(':')[5] === 'qmshutdown';
  }
  // What a view tells about the connection of its desktops. A Proxmox that is switched off, gone or whose settings cannot be opened is
  // not read: the state its VM was last seen in is no state then. Released apps know the first of these codes, not the last.
  told(n) {
    const error = this.roundError(n), unused = ['proxmox_not_configured', 'proxmox_settings_unreadable'].includes(error), read = this.reads.get(n);
    return { error: unused ? 'proxmox_not_configured' : error, unused, resources: !unused && read?.resourcesRevision && read.resourcesRevision === this.sealed(n) ? read.resources : null };
  }
  // told: of this desktop's connection, when several desktops are looked at (decorate).
  view(id, actor, staleMs = this.cacheMs * 2, told = null) {
    const desktop = this.store.db.prepare('SELECT pve_conn,pve_vmid,pve_power_status,pve_power_checked_at,pve_power_error FROM desktops WHERE id=?').get(id);
    told ??= this.told(desktop?.pve_conn);
    const stale = !!told.error || !desktop?.pve_power_checked_at || this.now() - desktop.pve_power_checked_at >= staleMs;
    const power = { state: told.unused ? 'unknown' : desktop?.pve_power_status ?? 'unknown', checkedAt: iso(desktop?.pve_power_checked_at), stale,
      error: told.error ?? desktop?.pve_power_error ?? null };
    const pending = this.active(id);
    // Whether this account may stop (정지) the VM now: the conditions submit
    // checks before Proxmox — a running VM with a fresh snapshot, idle or
    // still in this account's own confirmed qmshutdown (a stuck 종료), and no
    // settling result. Clients offer 정지 only while it is true; a broker
    // before client stop never reported it to a client.
    const canForceStop = power.state === 'running' && !power.stale && !power.error && (!pending || this.supersedable(pending, desktop, actor)) && !this.settling(id, power);
    const sample = told.resources?.get(id);
    const resources = sample ? { ...mergeResources(sample, desktop?.pve_power_status === 'running' ? this.hostReport(id) : null), stale: stale || sample.checkedAt !== power.checkedAt || !!power.error } : null;
    return { power, powerTask: this.taskPublic(this.latest(id, actor)), powerBusy: (!!pending && !this.returned(pending)) || this.settling(id, power), canForceStop, resources };
  }
  // The last CPU/memory/uptime sample of one VM for the administrator's 홈
  // (admin-resources.mjs). No Proxmox call. Null when these Proxmox settings
  // have none, the last read failed, or the sample is older than maxAgeMs.
  latestSample(id, maxAgeMs) {
    const { error, resources } = this.told(desktopConnection(this.store, id)), sample = error ? null : resources?.get(id), at = sample ? Date.parse(sample.checkedAt) : NaN;
    return Number.isFinite(at) && this.now() - at <= maxAgeMs ? sample : null;
  }
  decorate(desktops, actor, { staleMs } = {}) {
    const known = new Map(), told = id => { const n = desktopConnection(this.store, id); if (!known.has(n)) known.set(n, this.told(n)); return known.get(n); };
    return desktops.map(desktop => {
      // An approved PC carries its own power view (pc-power.mjs), never VM
      // power fields; CPU/memory are its Host's own report.
      if (desktop.kind === 'pc') return { ...desktop, ...(this.pc ? { pcPower: this.pc.listView(desktop.id, actor) } : {}), resources: pcResources(this.hostReport(desktop.id)) };
      const { power, powerTask, powerBusy, canForceStop, resources } = this.view(desktop.id, actor, staleMs, told(desktop.id));
      return { ...desktop, powerState: power.state, powerCheckedAt: power.checkedAt, powerStale: power.stale, powerError: power.error, powerTask, powerBusy, powerCanForceStop: canForceStop, resources };
    });
  }
  // answer: what Proxmox just said about it (again).
  async poll(row, answer = null) {
    if (!row || !row.active) return row;
    if (this.polls.has(row.id)) return this.polls.get(row.id).work;
    const n = desktopConnection(this.store, row.desktop_id);
    if ([...this.polls.values()].filter(other => other.n === n).length >= 16) throw new HttpError(503, 'power_busy');
    if (!answer && this.ago(row.checked_at) < 1000) return row;
    const promise = (async () => {
      if (!row.pve_task) {
        if (this.now() >= row.guard_until) this.store.db.prepare("UPDATE power_tasks SET status='unknown',active=0,checked_at=? WHERE id=? AND active=1").run(this.now(), row.id);
      } else {
        let config = null;
        try { config = this.config(n); } catch { /* Its connection was switched off or taken away: as with other settings. */ }
        if (!config || stamp(config.revision) !== row.config_stamp) {
          const held = this.now() < row.guard_until;
          this.store.db.prepare("UPDATE power_tasks SET status='unknown',active=?,checked_at=? WHERE id=? AND active=1").run(held ? 1 : 0, this.now(), row.id);
          // The Proxmox settings were saved between the power cut and the start.
          if (!held) { this.forget(row.id); if (row.action === 'reboot' && taskTypes.stop.includes(taskType(row)) && !this.elsewhere(row, n)) this.expectLate(row, 'off'); }
        } else {
          let result;
          try {
            if (!answer && this.mute(n)) throw new HttpError(502, 'proxmox_unreachable');
            result = answered(answer ?? await this.proxmox.task(config.value, row.pve_node, row.pve_task));
          } catch (error) { this.unanswered(row, error); return this.store.db.prepare('SELECT * FROM power_tasks WHERE id=?').get(row.id); }
          this.track(row).heard = this.steady();
          this.current(config);
          if (result.status === 'stopped' && result.exitStatus !== 'OK' && row.pve_task.split(':')[5] === 'qmstart' && await this.cardRefused(config.value, row)) result = { ...result, exitStatus: cardRefused };
          if (result.status === 'stopped') {
            const step = this.cycleStep(row, result.exitStatus);
            if (step && await this.cycleNext(row, step, config)) return this.store.db.prepare('SELECT * FROM power_tasks WHERE id=?').get(row.id);
            const type = row.pve_task.split(':')[5], asked = this.asked.has(row.id);
            this.forget(row.id);
            if (row.action === 'reboot' && type === 'qmreboot' && notShutDown.test(result.exitStatus)) this.expectLate(row, asked ? 'asked' : null);
            if (row.action === 'reboot' && taskTypes.stop.includes(type) && result.exitStatus !== 'OK' && !this.tracks.get(row.id)?.seen) this.expectLate(row, 'off');
          }
          // A late poll must not reactivate a shutdown after an atomic stop
          // reservation moved its guard to the replacement task.
          this.store.db.prepare('UPDATE power_tasks SET status=?,active=?,exit_status=?,checked_at=? WHERE id=? AND active=1').run(result.status, result.status === 'stopped' ? 0 : 1, result.status === 'stopped' ? result.exitStatus.slice(0,200) : null, this.now(), row.id);
          if (result.status === 'stopped') { this.outdate(n); if (result.exitStatus === cardRefused) this.store.audit('power_no_graphics', row.user_id, `${row.desktop_id}:${row.action}`); }
        }
      }
      return this.store.db.prepare('SELECT * FROM power_tasks WHERE id=?').get(row.id);
    })();
    this.polls.set(row.id, { n, work: promise });
    try { return await promise; } finally { this.polls.delete(row.id); }
  }
  // A power task ended: what was read before shows its desktop as it was.
  outdate(n) { const read = this.reading(n); read.attemptAt = null; read.outdated++; }
  async cardRefused(config, row) {
    if (typeof this.proxmox.taskLog !== 'function') return false;
    try { return (await this.proxmox.taskLog(config, row.pve_node, row.pve_task)).some(line => cardRefusal.test(line)); }
    catch { return false; } // the start failed all the same, without its reason
  }
  // The step that follows a finished Proxmox task of a power cycle, or null.
  cycleStep(row, exitStatus) {
    if (row.action !== 'reboot') return null;
    const type = row.pve_task.split(':')[5];
    if (type === 'qmreboot') return this.cycles.has(row.id) && notShutDown.test(exitStatus) && !this.hostBack(row.desktop_id) ? 'stop' : null;
    return taskTypes.stop.includes(type) && exitStatus === 'OK' && !this.tracks.get(row.id)?.seen ? 'start' : null;
  }
  // Submits that step. True: the task goes on (the step was submitted, or is
  // asked for again at the next poll). False: it ends with the result it has.
  // Asking twice is harmless: Proxmox.power reads the VM's state first.
  async cycleNext(row, step, config) {
    const place = () => this.store.db.prepare("SELECT pve_conn,pve_node,pve_vmid,pve_machine_uuid FROM desktops WHERE id=? AND kind='vm'").get(row.desktop_id), desktop = place();
    if (!desktop?.pve_machine_uuid || desktop.pve_conn !== config.n) return false;
    // The start is tried for cycleMs from its first try here: this server may
    // have been away since the power cut.
    if (step === 'start' && !this.starts.has(row.id)) this.starts.set(row.id, this.now());
    const since = step === 'start' ? this.starts.get(row.id) : row.submitted_at;
    const wait = () => {
      if (this.now() - since >= this.cycleMs) return false;
      this.store.db.prepare("UPDATE power_tasks SET status='running',checked_at=? WHERE id=? AND active=1").run(this.now(), row.id);
      return true;
    };
    if (step === 'stop' && !await this.lifeless(row, desktop, config)) return wait();
    // Started hours later, it would turn on a VM somebody has since left off.
    if (step === 'start' && this.now() - row.submitted_at >= this.startMs) { this.finishCycle(row, 'request_rejected'); return true; }
    let result, sent = false;
    try {
      result = await this.proxmox.power(config.value, desktop.pve_vmid, step, { node: desktop.pve_node, expectedUuid: desktop.pve_machine_uuid, beforeSubmit: () => {
        this.current(config);
        if (!samePlace(place(), desktop)) throw new HttpError(409, 'desktop_changed');
        if (step === 'stop') { if (this.hostBack(row.desktop_id) || this.agentUp(row.desktop_id)) throw new HttpError(409, 'desktop_changed'); this.mutationGuard(row.desktop_id); }
        sent = true; this.sending(row.id, row.desktop_id, step);
      } });
      if (!result || !validTask(result.node, result.task, desktop.pve_vmid, step)) throw new HttpError(502, 'proxmox_invalid_response');
    } catch (error) {
      // The request for the cut went out and its answer did not come. If the VM is
      // off next, the audit log has the cut.
      if (step === 'stop' && sent && ['proxmox_unreachable', 'proxmox_invalid_response'].includes(error?.code)) this.asked.add(row.id);
      if (error?.code === 'invalid_power_state') {
        if (step === 'stop' && this.asked.has(row.id)) this.auditForced(row);
        // Windows turned itself off after all.
        if (step === 'stop') return this.cycleNext(row, 'start', config);
        // The VM is on. After qmstop it was off, so somebody started it. A
        // high-availability stop (hastop) ends before the VM is off: wait.
        if (row.pve_task.split(':')[5] !== 'hastop') { this.finishCycle(row, 'OK'); return true; }
      }
      const later = step === 'start' || ['proxmox_unreachable', 'proxmox_invalid_response'].includes(error?.code) || (error?.code === 'desktop_changed' && !this.hostBack(row.desktop_id));
      if (later && wait()) return true;
      // The VM is off and was not started: not a successful restart.
      if (step === 'start') { this.finishCycle(row, 'request_rejected'); this.expectLate(row, 'off'); return true; }
      return false;
    }
    this.store.transaction(() => {
      this.store.db.prepare("UPDATE power_tasks SET status='running',exit_status=NULL,pve_node=?,pve_task=?,checked_at=?,guard_until=? WHERE id=? AND active=1").run(result.node, result.task, this.now(), this.now() + 30000, row.id);
      if (step === 'stop') this.auditForced(row);
    });
    if (step === 'start') this.asked.delete(row.id); // From here on a new Windows is its result, and nothing of it turns the VM off.
    return true;
  }
  auditForced(row) {
    if (this.forced.has(row.id)) return;
    this.store.audit('power_forced', row.user_id, `${row.desktop_id}:${row.id}`);
    this.forced.add(row.id);
  }
  forget(id) { this.cycles.delete(id); this.writes.delete(id); this.starts.delete(id); this.asked.delete(id); this.forced.delete(id); }
  // Whether Windows shows no life: its guest agent does not answer and it writes
  // nothing to its disks (two readings quietMs apart). A VM that is off needs
  // no cut, and the step that follows finds that out. One that does not answer,
  // or a first reading, is no. A Proxmox that does not tell the writes (none, or
  // 0 since the VM was started, which it also says when it cannot read them)
  // leaves open whether Windows is at work: it gets blindMs from the restart.
  // Once the writes have been read, a reading without them is no.
  async lifeless(row, desktop, config) {
    if (typeof this.proxmox.vmStatus !== 'function') return !this.agentUp(row.desktop_id);
    let live;
    try { live = await this.proxmox.vmStatus(config.value, desktop.pve_node, desktop.pve_vmid); } catch { return false; }
    this.current(config);
    if (live.status === 'stopped') return true;
    if (this.agentUp(row.desktop_id)) return false;
    if (!Number.isSafeInteger(live.diskWriteBytes) || live.diskWriteBytes <= 0) return !this.writes.has(row.id) && this.now() - row.submitted_at >= this.blindMs;
    const last = this.writes.get(row.id), now = this.now();
    if (last && now - last.at < this.quietMs) return false;
    this.writes.set(row.id, { at: now, bytes: live.diskWriteBytes });
    return !!last && live.diskWriteBytes >= last.bytes && (live.diskWriteBytes - last.bytes) * this.quietMs < this.quietBytes * (now - last.at);
  }
  finishCycle(row, exitStatus) {
    this.store.db.prepare("UPDATE power_tasks SET status='stopped',active=0,exit_status=?,checked_at=? WHERE id=? AND active=1").run(exitStatus, this.now(), row.id);
    this.forget(row.id); this.outdate(desktopConnection(this.store, row.desktop_id));
  }
  // --- late-start-v1 ----------------------------------------------------------
  restoreLate() {
    try {
      for (const [id, value] of Object.entries(JSON.parse(this.store.setting(lateStartSetting) ?? '{}'))) {
        if (typeof value?.task !== 'string' || !Number.isSafeInteger(value.since)) continue;
        // (Written by a server with a single connection it has no number: the desktop has been where it is.)
        this.late.set(id, { task: value.task, since: value.since, off: ['asked', 'off'].includes(value.off) ? value.off : null, back: Number.isSafeInteger(value.back) ? value.back : null, conn: Number.isSafeInteger(value.conn) ? value.conn : desktopConnection(this.store, id) });
      }
    } catch { /* Without it the VM stays off until somebody starts it, as before. */ }
  }
  saveLate() {
    const value = JSON.stringify(Object.fromEntries([...this.late].map(([id, { task, since, off, back, conn }]) => [id, { task, since, off, back, conn }])));
    this.store.db.prepare('INSERT INTO settings(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value').run(lateStartSetting, value);
  }
  expectLate(row, off) { this.late.set(row.desktop_id, { task: row.id, since: this.now(), off, back: null, conn: desktopConnection(this.store, row.desktop_id) }); this.saveLate(); }
  dropLate(id) { if (this.late.delete(id)) this.saveLate(); }
  // Asked every lateEveryMs (http.mjs). A task nobody follows any more is
  // read here too: how a restart ended decides whether its VM belongs to the
  // list, and a Proxmox that is silent ends what it holds (proxmox-silent-v1).
  async startLate() {
    const tasks = this.store.db.prepare('SELECT * FROM power_tasks WHERE active=1').all(), kept = new Set([...tasks.map(row => row.id), ...this.givenUp.values()]);
    // A new Windows is looked for while it is young: later it has run as long as the one before the restart.
    for (const row of tasks) this.returned(row);
    for (const [id, track] of this.tracks) if (!kept.has(id) && this.steady() - track.heard > this.silentMs) this.tracks.delete(id);
    const each = async asks => { for (let at = 0; at < asks.length; at += 8) await Promise.allSettled(asks.slice(at, at + 8).map(ask => ask())); };
    // Every Proxmox has its own line: one that does not answer holds up its own desktops only.
    const of = id => desktopConnection(this.store, id), waiting = tasks.filter(row => this.now() - row.submitted_at > 60000);
    await Promise.allSettled([...new Set([...waiting.map(row => row.desktop_id), ...this.late.keys(), ...this.givenUp.keys()].map(of))].map(async n => {
      if (this.lateBusy.has(n)) return;
      this.lateBusy.add(n);
      try {
        if (n !== null && this.dead(n)) void this.ask(n);
        await each(waiting.filter(row => of(row.desktop_id) === n).map(row => () => this.poll(this.active(row.desktop_id))));
        for (const [id, entry] of [...this.late]) if (of(id) === n) await this.lateStep(id, entry).catch(() => {});
        await each([...this.givenUp.keys()].filter(id => of(id) === n).map(id => async () => this.askAgain(id)));
      } finally { this.lateBusy.delete(n); }
    }));
  }
  async lateStep(id, entry) {
    const newest = () => this.store.db.prepare('SELECT id,user_id FROM power_tasks WHERE desktop_id=? ORDER BY submitted_at DESC,rowid DESC LIMIT 1').get(id);
    const over = () => this.late.get(id) !== entry || newest()?.id !== entry.task || this.now() - entry.since >= this.lateMs || desktopConnection(this.store, id) !== entry.conn;
    if (over()) { if (this.late.get(id) === entry) this.dropLate(id); return; }
    if (this.hostBack(id)) {
      entry.alive = this.now();
      if (entry.back === null) { entry.back = this.now(); this.saveLate(); }
      if (this.now() - entry.back >= this.lateBackMs) this.dropLate(id);
      return;
    }
    await this.poll(this.active(id)); // an own start whose answer was lost, until its guard ends
    if (this.active(id)) return;
    const live = await this.probe(id), now = this.now();
    if (!live || over()) return;
    if (live.state === 'running') {
      // On again: an own start whose answer was lost, or somebody started it.
      if (entry.tries || (Number.isSafeInteger(live.uptimeSeconds) && live.uptimeSeconds * 1000 < now - entry.since)) return this.dropLate(id);
      if (entry.off !== null) { entry.off = null; this.saveLate(); }
      const bytes = live.diskWriteBytes, last = entry.wrote;
      if (!Number.isSafeInteger(bytes) || bytes <= 0) return;
      if (last && now > last.at && (bytes - last.bytes) * this.quietMs >= this.quietBytes * (now - last.at)) entry.alive = now;
      entry.wrote = { at: now, bytes };
      return;
    }
    if (entry.off === null && !(now - entry.alive < this.lateAliveMs)) return this.dropLate(id);
    if (entry.off === 'asked') { this.auditForced({ id: entry.task, desktop_id: id, user_id: newest().user_id }); this.forced.delete(entry.task); }
    if (entry.off !== 'off') { entry.off = 'off'; this.saveLate(); }
    const desktop = () => {
      const value = this.store.db.prepare("SELECT * FROM desktops WHERE id=? AND kind='vm'").get(id);
      if (!value) throw new HttpError(404, 'desktop_not_found');
      return value;
    };
    try { await this.submit(desktop, newest().user_id, 'start'); this.dropLate(id); }
    catch (error) {
      // Proxmox refused it or did not answer: asked again, five times in all.
      // What the server itself holds back for a moment is not counted.
      if (!error?.powerTask) return;
      entry.tries = (entry.tries ?? 0) + 1;
      if (entry.tries >= 5) return this.dropLate(id);
      entry.task = error.powerTask; this.saveLate();
    }
  }
  // refreshSoon for one desktop: only its own Proxmox is read.
  async desktopSoon(id, options) { const n = desktopConnection(this.store, id); if (n !== null && this.sealed(n)) await this.connectionSoon(n, options); }
  async status(authorize, actor, taskId) {
    const desktop = authorize();
    if (taskId !== undefined) {
      if (!/^[0-9a-f-]{36}$/.test(taskId)) throw new HttpError(404, 'power_task_not_found');
      const task = this.store.db.prepare('SELECT * FROM power_tasks WHERE id=? AND desktop_id=? AND user_id=?').get(taskId, desktop.id, actor);
      if (!task) throw new HttpError(404, 'power_task_not_found');
      await this.follow(task); authorize(); await this.desktopSoon(desktop.id); authorize();
      return { ...this.view(desktop.id, actor), powerTask: this.taskPublic(this.store.db.prepare('SELECT * FROM power_tasks WHERE id=?').get(taskId)) };
    }
    await this.follow(this.active(desktop.id)); authorize(); await this.desktopSoon(desktop.id); authorize();
    return this.view(desktop.id, actor);
  }
  async submit(authorize, actor, action, { legacyAdmin = false, cutPower = false } = {}) {
    // legacyAdmin is supplied only by the authenticated administration route,
    // never by a request body, and only shapes its response. Every account
    // gets the same actions on the VMs it is authorized for (assignment for
    // the client route); historical task records are retained unchanged.
    // cutPower: the account agreed that a Windows that does not shut down
    // loses its power (power-cycle-v1); a restart only.
    if (!actions.has(action) || typeof cutPower !== 'boolean' || (cutPower && action !== 'reboot')) throw new HttpError(400, 'invalid_power_action');
    let desktop = authorize();
    this.mutationGuard(desktop.id);
    const n = desktopConnection(this.store, desktop.id);
    if (await this.stillDead(n)) throw new HttpError(503, 'power_status_unavailable');
    // An office's desktops are turned on one after the other, a second apart, and Proxmox takes the later ones slowly.
    if ((this.mutations.get(n) ?? 0) >= 32) throw new HttpError(503, 'power_busy');
    this.mutations.set(n, (this.mutations.get(n) ?? 0) + 1);
    try {
      await this.poll(this.active(desktop.id));
      // The last one ended without a result: this VM gets no other while it may still be at work.
      if (!this.active(desktop.id) && !await this.askAgain(desktop.id)) throw new HttpError(503, 'power_status_unavailable');
      desktop = authorize();
      const pending = this.active(desktop.id);
      if (pending && !(action === 'stop' && this.supersedable(pending, desktop, actor))) throw new HttpError(409, 'power_in_progress');
      await this.desktopSoon(desktop.id); desktop = authorize();
      let before = this.view(desktop.id, actor).power;
      // Proxmox takes long to tell about every VM while it starts several at once: this one alone is asked then, and the first answer of
      // the two counts. The same when the reading is there but Proxmox had not told about this VM in time. Not one that is gone or whose
      // number another VM has.
      const slow = 'proxmox_unreachable', unread = power => power.stale || power.error === slow;
      if (unread(before)) {
        const failed = this.store.db.prepare('SELECT pve_power_error FROM desktops WHERE id=?').get(desktop.id)?.pve_power_error;
        const whole = this.desktopSoon(desktop.id, { waitMs: this.submitMs }), alone = !failed || failed === slow ? this.probe(desktop.id).catch(() => null) : null;
        let live = await Promise.race([alone, whole.then(() => null, () => null)]);  // (its failure counts only when it is waited for)
        if (!live && unread(this.view(desktop.id, actor).power)) { live = await alone; if (!live) await whole; }
        desktop = authorize(); before = this.view(desktop.id, actor).power;
        if (live && unread(before)) before = { ...before, state: live.state, stale: false, error: null };
      }
      if (before.stale || before.error || before.state === 'unknown') throw new HttpError(503, 'power_status_unavailable');
      if (this.settling(desktop.id, before)) throw new HttpError(409, 'power_in_progress');
      if (before.state !== (action === 'start' ? 'stopped' : 'running')) throw new HttpError(409, 'invalid_power_state');
      // This VM is off and its Host answers: the same Windows runs in another place (moved to another Proxmox, or a restored copy), and
      // this one would be its double, with the same registration.
      if (action === 'start' && await this.hostAnswers(desktop.id)) throw new HttpError(409, 'desktop_runs_elsewhere');
      desktop = authorize();
      const config = this.config(n), now = this.now(), id = randomUUID();
      const place = () => this.store.db.prepare("SELECT pve_conn,pve_node,pve_vmid,pve_machine_uuid FROM desktops WHERE id=? AND kind='vm'").get(desktop.id), from = place();
      let superseded = null;
      this.mutationGuard(desktop.id);
      this.store.transaction(() => {
        const blocking = this.active(desktop.id);
        if (blocking && !(action === 'stop' && this.supersedable(blocking, desktop, actor))) throw new HttpError(409, 'power_in_progress');
        this.store.db.prepare('DELETE FROM power_tasks WHERE active=0 AND submitted_at<?').run(now - 7 * 86400000);
        this.store.db.prepare('DELETE FROM power_tasks WHERE id IN (SELECT id FROM power_tasks WHERE active=0 ORDER BY submitted_at DESC LIMIT -1 OFFSET 10000)').run();
        if (blocking) {
          superseded = blocking;
          this.store.db.prepare('UPDATE power_tasks SET active=0 WHERE id=? AND active=1').run(blocking.id);
        }
        if (this.store.db.prepare('SELECT count(*) AS n FROM power_tasks WHERE active=1').get().n >= 1000) throw new HttpError(503, 'power_busy');
        this.store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,submitted_at,guard_until,config_stamp) VALUES(?,?,?,?,'submitted',?,?,?)").run(id, desktop.id, actor, action, now, now + 30000, stamp(config.revision));
      });
      this.sending(id, desktop.id, action);
      let result;
      try {
        result = await this.proxmox.power(config.value, desktop.pve_vmid, action, { node: desktop.pve_node, expectedUuid: desktop.pve_machine_uuid, overruleShutdown: !!superseded, beforeSubmit: () => { const current = authorize(); if (current.pve_node !== desktop.pve_node || current.pve_vmid !== desktop.pve_vmid || current.pve_machine_uuid !== desktop.pve_machine_uuid || from?.pve_conn !== n || !samePlace(place(), from)) throw new HttpError(409, 'desktop_changed'); this.current(config); this.mutationGuard(desktop.id); this.sending(id, desktop.id, action); } });
        if (!result || !validTask(result.node, result.task, desktop.pve_vmid, action)) throw new HttpError(502, 'proxmox_invalid_response');
      } catch (error) {
        const uncertain = error.code === 'proxmox_unreachable' || error.code === 'proxmox_invalid_response';
        this.store.transaction(() => {
          this.store.db.prepare("UPDATE power_tasks SET status=?,active=?,exit_status=?,checked_at=? WHERE id=?").run(uncertain ? 'unknown' : 'stopped', uncertain ? 1 : 0, uncertain ? null : 'request_rejected', this.now(), id);
          if (superseded) {
            if (uncertain) this.store.db.prepare("UPDATE power_tasks SET status='unknown',exit_status=NULL,checked_at=? WHERE id=? AND active=0").run(this.now(), superseded.id);
            else this.store.db.prepare('UPDATE power_tasks SET active=1 WHERE id=? AND active=0').run(superseded.id);
          }
        });
        this.store.audit('power_failed', actor, `${desktop.id}:${action}`);
        if (error && typeof error === 'object') error.powerTask = id; // for lateStep
        throw error;
      }
      this.store.transaction(() => {
        this.store.db.prepare('UPDATE power_tasks SET pve_node=?,pve_task=?,checked_at=? WHERE id=?').run(result.node, result.task, this.now(), id);
        if (cutPower) this.cycles.add(id);
        if (superseded) {
          this.store.db.prepare("UPDATE power_tasks SET status='superseded',exit_status=NULL,checked_at=? WHERE id=? AND active=0").run(this.now(), superseded.id);
          this.store.audit('power_superseded', actor, `${desktop.id}:${superseded.id}:${id}`);
        }
        this.store.audit('power_submitted', actor, `${desktop.id}:${action}`);
      });
      authorize();
      const response = this.view(desktop.id, actor);
      return legacyAdmin ? { task: result.task, node: result.node, vmid: desktop.pve_vmid, action, status: 'submitted', ...response } : response;
    } finally { const left = this.mutations.get(n) - 1; if (left) this.mutations.set(n, left); else this.mutations.delete(n); }
  }
}
