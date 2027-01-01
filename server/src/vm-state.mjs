// The broker's one explicit VM state machine (overview: ARCHITECTURE.md, "VM state").
//
// Signals:   (1) power tasks the broker issued, (2) Proxmox VM status,
//            (3) QEMU guest agent ping (optional, privilege-gated),
//            (4) Host connection events (connected / ready / disconnected /
//                session), which arrive instantly over the Host channel.
// Output:    { state, reason, revision } per VM. `state` is what a tile shows:
//   off              꺼짐
//   starting         켜는 중            start task in flight (or just done, Proxmox not yet running)
//   windows_starting Windows 시작 중    Proxmox running, agent not answering, Host not connected
//   preparing        Host connected, Windows login / virtual display / session coming up (grace window)
//   host_wait        연결 준비 중       agent answers / Host connected but not ready yet
//   ready            연결 가능          Host connected and ready
//   in_use           사용 중            a session is active
//   stopping         종료 중            shutdown / stop in flight or not yet seen as stopped
//   rebooting        다시 시작 중       reboot task in flight
//   host_lost        Host 연결 끊김     the Host dropped, VM healthy (agent answers), or
//                                      the Host stayed away past its wait (see "How a Host left")
//   host_offline     Host 연결 안 됨    running, no Host, nothing says it is booting
//   unknown          확인 중            Proxmox status unavailable
// `reason` is a fixed code (never free text). `revision` only grows, also
// across broker restarts (milliseconds), so a client ignores an older answer.
//
// The pure function `deriveVmState` decides; `VmStates` collects the signals:
// events set per-VM memory, and a bounded per-VM watch (Proxmox status of that
// one VM every 1-5 s, at most `watchMs`) runs only while a transition is open:
// after a power task, and after a Host drop that nothing explains. A Host still
// away when that watch ends is followed once a minute (`follow`), so the guest
// agent's word does not go stale.
//
// How a Host left (away-limit-v1, 2026-12-19). A frozen Windows read
// "Windows 시작 중" or "Host가 돌아오면 자동으로 바뀌어요" for hours, because a
// drop had no end. The way the channel ended tells the two apart:
//   silent  the heartbeat stopped with no goodbye: Windows froze, crashed or
//           lost its network. After `lostMs` the reason is
//           windows_not_responding, unless the agent answers.
//   other   the Host said it was stopping, or its connection was closed:
//           Windows is shutting down or restarting, possibly installing
//           updates, and a forced restart could damage it. Only after
//           `restartMs` is the reason host_not_back.
// Both are reasons of host_lost, which released clients already draw.

import { desktopConnection } from './proxmox-connections.mjs';

const SCHEDULE = [1000, 1000, 1500, 2000, 2000, 3000, 5000];

// What the Host says is still missing before it can stream, as the clients
// read it (same precedence as the Windows/Android clients: the console
// preparation reason while no interactive session, else the viewport failure
// reason). Returns null (nothing missing / nothing reported),
//   { transient: 'windows_login' | 'display_preparing' | 'session_preparing' }
//   -- a normal step right after the Host connected (auto-logon, virtual display coming up), or
//   { transient: null }  -- a definite failure or a state that needs a person
//   (driver missing/untrusted, administrator required, reboot required, recovery,
//   conflicts, locked or RDP-held session, anything this broker does not know).
const LOGIN_CODES = new Set(['windows_login_required']);
const SESSION_CODES = new Set(['no_interactive_session', 'windows_session_unknown', 'viewport_probe_pending', 'viewport_probe_failed', 'viewport_probe_timeout', 'viewport_support_unavailable', 'viewport_connector_identity_unavailable', 'viewport_connector_identity_ambiguous', 'viewport_ccd_query_failed', 'viewport_ccd_source_invalid', 'viewport_ccd_snapshot_limit', 'viewport_topology_changed', 'viewport_ccd_validate_failed', 'mode_catalog_failed', 'mode_catalog_timeout', 'mode_catalog_cancelled', 'mode_catalog_registration_timeout', 'mode_catalog_not_verified', 'owned_device_restart_failed', 'owned_device_restart_status_unavailable']);
const DISPLAY_CODES = new Set(['owned_virtual_output_inactive', 'owned_virtual_display_not_ready', 'native_display_not_ready', 'native_topology_not_ready', 'native_display_change_pending', 'viewport_sources_unavailable', 'monitor_not_available', 'host_maintenance', 'viewport_busy']);
export function classifyHostPreparation(desktop) {
  const host = desktop?.host;
  if (!host?.connected) return null;
  const caps = host.capabilities;
  if (host.capabilitiesPending) return { transient: 'session_preparing' };
  if (!caps) return null; // a legacy Host reports nothing to classify
  const consolePrep = desktop.consolePreparation;
  const code = consolePrep?.supported === true && caps.interactiveSession !== true ? consolePrep.reason : caps.viewportFailureReason;
  if (typeof code === 'string' && code !== '') {
    if (LOGIN_CODES.has(code)) return { transient: 'windows_login' };
    if (DISPLAY_CODES.has(code)) return { transient: 'display_preparing' };
    if (SESSION_CODES.has(code)) return { transient: 'session_preparing' };
    return { transient: null };
  }
  if (caps.interactiveSession === false) return { transient: 'windows_login' };
  if (caps.virtualDisplayReady === false) return { transient: 'display_preparing' };
  return { transient: 'session_preparing' };
}

// How long a Host may be away before its return stops being the ordinary case.
const awayLimit = (dropKind, { lostMs, restartMs }) => dropKind === 'silent' ? lostMs : restartMs;

export function deriveVmState({ now, power, powerStale, powerError, task, uptimeSeconds, host, ready, session, agent, droppedAt, reconnected = false, bootMs = 300000, settleMs = 20000, hostConnectedAt = null, preparation = null, preparingMs = 180000, dropKind = null, lostMs = 180000, restartMs = 1800000 }) {
  // Proxmox does not say how the VM is. A connected Host does, its Windows runs: what stands between it and a stream is the same then, and
  // neither the Console nor a restart (the clients' words for an unknown state) would work without Proxmox.
  const unread = powerError || powerStale || power === 'unknown';
  if (unread && (!host || task.active)) return { state: 'unknown', reason: 'power_status_unavailable' };
  const { active, last } = task;
  const lastOk = last && last.status === 'stopped' && last.exit_status === 'OK' && last.checked_at !== null ? last : null;
  const recent = (limit) => lastOk && now - lastOk.checked_at < limit;
  const failed = last && last.status === 'stopped' && last.exit_status !== 'OK' && last.checked_at !== null && now - last.checked_at < 60000;
  if (active) {
    if (active.action === 'start') return { state: 'starting', reason: 'power_task_start' };
    if (active.action === 'reboot') return { state: 'rebooting', reason: 'power_task_reboot' };
    return { state: 'stopping', reason: `power_task_${active.action}` };
  }
  if (power === 'stopped' && !unread) {
    // The start finished but the status read still says stopped.
    if (recent(settleMs) && lastOk.action === 'start') return { state: 'starting', reason: 'awaiting_proxmox' };
    // Proxmox ends a reboot's task at the shutdown and starts the VM after it.
    if (recent(settleMs) && lastOk.action === 'reboot') return { state: 'rebooting', reason: 'awaiting_proxmox' };
    return { state: 'off', reason: failed ? 'power_task_failed' : 'proxmox_stopped' };
  }
  // power === 'running'
  if (recent(settleMs) && (lastOk.action === 'shutdown' || lastOk.action === 'stop')) return { state: 'stopping', reason: 'awaiting_proxmox' };
  // A reboot just acknowledged leaves the old Host connected until Windows drops it.
  if (host && !reconnected && recent(settleMs) && lastOk.action === 'reboot') return { state: 'rebooting', reason: 'awaiting_host_drop' };
  if (host) {
    if (!ready) {
      // Right after the Host connected the missing pieces are normal boot steps:
      // progress, not a warning. After the grace window, or for a definite
      // failure, the clients' own attention texts apply.
      if (preparation?.transient && Number.isFinite(hostConnectedAt) && now - hostConnectedAt >= 0 && now - hostConnectedAt < preparingMs) return { state: 'preparing', reason: preparation.transient };
      return { state: 'host_wait', reason: 'host_preparing' };
    }
    return session ? { state: 'in_use', reason: 'session_active' } : { state: 'ready', reason: failed ? 'power_task_failed' : 'host_ready' };
  }
  const rebooted = recent(bootMs) && lastOk.action === 'reboot';
  const started = recent(bootMs) && lastOk.action === 'start';
  const booting = rebooted || started || (Number.isFinite(uptimeSeconds) && uptimeSeconds * 1000 < bootMs);
  if (booting) {
    if (agent === 'up') return { state: 'host_wait', reason: 'agent_up' };
    return { state: 'windows_starting', reason: rebooted ? 'rebooting' : 'booting' };
  }
  if (droppedAt !== null && droppedAt !== undefined) {
    // The Host went away without the broker asking for it.
    if (now - droppedAt >= awayLimit(dropKind, { lostMs, restartMs })) return { state: 'host_lost', reason: dropKind === 'silent' && agent !== 'up' ? 'windows_not_responding' : 'host_not_back' };
    if (agent === 'down') return { state: 'windows_starting', reason: 'restarting' };
    return { state: 'host_lost', reason: agent === 'up' ? 'host_disconnected_vm_healthy' : 'host_disconnected' };
  }
  return { state: 'host_offline', reason: agent === 'up' ? 'agent_up_no_host' : 'host_not_connected' };
}

// The desktops whose Host fell silent, { desktop id: since }, kept across a
// restart of this server: after an update, a frozen Windows would otherwise
// read as an ordinary missing Host and lose the restart that may cut its power.
export const awaySetting = 'vm_away';

export class VmStates {
  constructor({ store, power, relay, onChange = () => {}, now = Date.now, schedule = SCHEDULE, watchMs = 180000, bootMs = 300000, preparingMs = 180000, maxWatches = 64, agentRetryMs = 600000, lostMs = 180000, restartMs = 1800000, followMs = 60000, followForMs = 86400000, sleep = ms => new Promise(resolve => setTimeout(resolve, ms)) }) {
    Object.assign(this, { store, power, relay, onChange, now, schedule, watchMs, bootMs, preparingMs, maxWatches, lostMs, restartMs, followMs, followForMs, sleep });
    this.agentDenied = new Map(); // number of a connection -> when its Proxmox last refused the guest agent
    this.agentRetryMs = agentRetryMs;
    this.mem = new Map();
    this.watches = new Map();
    this.follows = new Map();
    this.closed = false;
    this.saved = '{}';
    this.restore();
  }
  restore() {
    try {
      const away = JSON.parse(this.saved = this.store.setting(awaySetting) ?? '{}'), vms = new Set(this.store.registeredVmTargets().map(value => value.desktopId)), now = this.now();
      for (const [id, since] of Object.entries(away)) {
        if (!vms.has(id) || !Number.isSafeInteger(since) || since > now || now - since >= this.followForMs) continue;
        const memory = this.memory(id);
        memory.dropKind = 'silent';
        // A restart that was under way decides whether it is still away (run).
        if (this.power.active(id)) memory.beforeReboot = { droppedAt: since, dropKind: 'silent' }; else memory.droppedAt = since;
        void this.watch(id);
      }
    } catch { /* Without it the card says host_offline, as before. */ }
  }
  save() {
    const away = {};
    for (const [id, memory] of this.mem) {
      const { droppedAt, dropKind } = memory.droppedAt !== null ? memory : memory.beforeReboot ?? {};
      if (dropKind === 'silent' && Number.isSafeInteger(droppedAt)) away[id] = droppedAt;
    }
    const value = JSON.stringify(away);
    if (value === this.saved) return;
    this.saved = value;
    try { this.store.db.prepare('INSERT INTO settings(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value').run(awaySetting, value); } catch { this.saved = null; /* The next change writes it. */ }
  }
  // The identity's refusal is remembered (no error spam) but retried after a
  // while, so an administrator who adds the privilege is picked up without a
  // broker restart; saving the Proxmox connection also clears it. Each
  // Proxmox server has an identity of its own (n: its connection).
  agentRefused(n) { return this.agentDenied.has(n) && this.now() - this.agentDenied.get(n) < this.agentRetryMs; }
  resetAgentDenial(n) { this.agentDenied.delete(n); }
  memory(id) {
    let value = this.mem.get(id);
    if (!value) { value = { revision: 0, key: null, agent: null, agentEnabled: null, droppedAt: null, dropKind: null, beforeReboot: null }; this.mem.set(id, value); }
    return value;
  }
  // This desktop is gone, or is another VM now (desktop-kind.mjs): nothing learned of the old one counts.
  forget(id) {
    const memory = this.mem.get(id);
    if (!memory) return;
    memory.droppedAt = memory.beforeReboot = null;
    this.mem.delete(id); this.follows.delete(id); this.save();
  }
  // --- signals --------------------------------------------------------------
  hostEvent(id, kind, detail) {
    const memory = this.memory(id);
    if (kind === 'connected' || kind === 'ready') { memory.droppedAt = null; memory.agent = null; memory.beforeReboot = null; }
    if (kind === 'connected') { memory.reconnected = true; memory.hostConnectedAt = this.now(); }
    if (kind === 'disconnected') memory.hostConnectedAt = null;
    if (kind === 'disconnected' && detail?.unexpected && !this.power.holds(id)) {
      memory.droppedAt = this.now();
      memory.dropKind = detail.reason === 'host_timeout' ? 'silent' : 'other';
      this.save();
      this.onChange(id);
      return this.watch(id);
    }
    this.save();
    this.onChange(id);
    return undefined;
  }
  // A power request the broker accepted: follow it until the VM really is in
  // the state it was asked for.
  powerEvent(id) {
    const memory = this.memory(id);
    // A restart that fails leaves the desktop as it was: see run().
    memory.beforeReboot = memory.droppedAt !== null && !this.relay.hostConnected(id) ? { droppedAt: memory.droppedAt, dropKind: memory.dropKind } : null;
    memory.droppedAt = null; memory.agent = null; memory.reconnected = false; memory.hostConnectedAt = null;
    this.save();
    this.onChange(id);
    return this.watch(id);
  }
  watch(id) {
    if (this.closed) return;
    const existing = this.watches.get(id);
    if (existing) { existing.until = this.now() + this.watchMs; return existing.done; }
    // So many at once for each Proxmox: those of one that does not answer stay open longest.
    const n = desktopConnection(this.store, id);
    if ([...this.watches.values()].filter(other => other.n === n).length >= this.maxWatches) return undefined;
    const watch = { until: this.now() + this.watchMs, done: null, n };
    this.watches.set(id, watch);
    watch.done = this.run(id, watch).catch(() => {}).finally(() => { if (this.watches.get(id) === watch) this.watches.delete(id); });
    return watch.done;
  }
  async run(id, watch) {
    const memory = this.memory(id);
    let step = 0;
    // Proxmox gives a Windows that does not answer a minute to shut down (or the
    // VM's own "startup" time) before the restart fails or cuts the power
    // (power-cycle-v1, power.mjs): that answer is waited for, and so is the rest
    // of the power cycle (its cycleMs for the cut and again for the start).
    const open = () => this.now() < watch.until || (memory.beforeReboot !== null && !!this.power.active(id) && this.now() < watch.until + 3 * this.watchMs);
    while (!this.closed && open()) {
      await this.sleep(this.schedule[Math.min(step++, this.schedule.length - 1)]);
      if (this.closed) return;
      let changed = false;
      const active = this.power.active(id);
      if (active) {
        const before = active.status;
        const polled = await this.power.poll(active).catch(() => null);
        if (polled && (polled.status !== before || !polled.active)) changed = true;
      }
      // The task is over (whoever polled it). If it failed, the Host has been
      // away since it left, not since the task.
      if (memory.beforeReboot && !this.power.active(id)) {
        if (this.power.taskState(id).last?.exit_status !== 'OK' && !this.relay.hostConnected(id)) { Object.assign(memory, memory.beforeReboot); changed = true; }
        memory.beforeReboot = null;
        this.save();
      }
      let probe = null;
      try { probe = await this.power.probe(id); } catch { /* The next step asks again; the slow sync is the backstop. */ }
      if (probe?.changed) changed = true;
      if (probe) memory.probe = { uptimeSeconds: probe.uptimeSeconds, at: this.now() };
      const state = probe?.state ?? this.power.view(id, null).power.state;
      const host = this.relay.hostConnected(id);
      if (state === 'running' && !host && probe) changed = await this.checkAgent(id, memory, probe) || changed;
      if (state !== 'running') memory.agent = null;
      if (changed) this.onChange(id);
      if (this.finished(id, state, host)) { this.onChange(id); return; }
    }
    if (this.closed) return;
    this.onChange(id);
    if (memory.droppedAt !== null && this.follows.get(id) !== memory.droppedAt) void this.follow(id, memory.droppedAt).catch(() => {});
  }
  // The Host is still away when its watch ends: ask about this one VM once a
  // minute until it returns, the VM stops, a power action or a new drop takes
  // over, or a day has passed.
  async follow(id, since) {
    const memory = this.memory(id), until = this.now() + this.followForMs, limitAt = since + awayLimit(memory.dropKind, this);
    const current = () => !this.closed && memory.droppedAt === since;
    this.follows.set(id, since);
    try {
      let past = this.now() >= limitAt;
      while (current() && this.now() < until) {
        await this.sleep(past ? this.followMs : Math.max(1000, Math.min(this.followMs, limitAt - this.now())));
        if (!current() || this.relay.hostConnected(id)) return;
        let changed = false, probe = null;
        try { probe = await this.power.probe(id); } catch { /* The next step asks again. */ }
        if (!current()) return;
        if (probe) memory.probe = { uptimeSeconds: probe.uptimeSeconds, at: this.now() };
        if (probe?.state === 'stopped') { memory.droppedAt = null; memory.agent = null; this.save(); this.onChange(id); return; }
        if (probe?.changed) changed = true;
        if (probe?.state === 'running') changed = await this.checkAgent(id, memory, probe) || changed;
        if (!current()) return;
        if (!past && this.now() >= limitAt) past = changed = true;
        if (changed) this.onChange(id);
      }
    } finally { if (this.follows.get(id) === since) this.follows.delete(id); }
  }
  // The guest agent is only asked while Windows' state is in question, only
  // for VMs whose Proxmox config enables it, and never again after the
  // identity was refused (no error spam; see docs).
  async checkAgent(id, memory, probe) {
    if (this.agentRefused(probe.conn) || typeof this.power.proxmox.agentPing !== 'function') return false;
    try {
      const config = this.power.config(probe.conn);
      if (memory.agentEnabled === null) memory.agentEnabled = await this.power.proxmox.agentEnabled(config.value, probe.node, probe.vmid);
      if (!memory.agentEnabled) return false;
      const result = await this.power.proxmox.agentPing(config.value, probe.node, probe.vmid);
      this.power.current(config); // other settings by now: this was about the ones before
      if (result === 'denied') { this.agentDenied.set(probe.conn, this.now()); memory.agent = null; return false; }
      this.resetAgentDenial(probe.conn);
      const before = memory.agent;
      memory.agent = result;
      return before !== result;
    } catch { return false; }
  }
  finished(id, state, host) {
    if (this.power.active(id)) return false;
    const { last } = this.power.taskState(id);
    const settling = last && last.status === 'stopped' && last.exit_status === 'OK' && this.now() - last.checked_at < this.power.settleMs;
    if (state === 'stopped') return !host && !(settling && (last.action === 'start' || last.action === 'reboot'));
    // A reboot just acknowledged leaves the old Host connected until Windows drops it.
    if (state === 'running' && host && this.relay.hostReady(id) && !(settling && (last.action === 'shutdown' || last.action === 'stop' || last.action === 'reboot'))) return true;
    return false;
  }
  // Whether its guest agent answered last time (asked while its Host is away).
  agentUp(id) { return this.mem.get(id)?.agent === 'up'; }
  // Whether a restart of this desktop may end in a power cut (power-cycle-v1,
  // power.mjs): exactly while its state is windows_not_responding.
  frozen(id) {
    const memory = this.memory(id);
    return memory.droppedAt !== null && memory.dropKind === 'silent' && memory.agent !== 'up' &&
      this.now() - memory.droppedAt >= this.lostMs && !this.relay.hostConnected(id) && !this.power.active(id);
  }
  // The newer of the inventory's uptime and the last per-VM probe's, advanced
  // by the time since it was read.
  uptime(memory, desktop) {
    const sample = desktop.resources, sampleAt = sample?.checkedAt ? Date.parse(sample.checkedAt) : 0;
    const probe = memory.probe;
    if (probe && Number.isFinite(probe.uptimeSeconds) && probe.at >= sampleAt) return probe.uptimeSeconds + Math.max(0, (this.now() - probe.at) / 1000);
    return sample?.uptimeSeconds;
  }
  // --- output ---------------------------------------------------------------
  decorate(desktops) {
    return desktops.map(desktop => {
      const id = desktop.id, memory = this.memory(id);
      if (desktop.kind !== 'vm') return desktop;
      const verdict = deriveVmState({
        now: this.now(), power: desktop.powerState, powerStale: desktop.powerStale, powerError: desktop.powerError,
        task: this.power.taskState(id), uptimeSeconds: this.uptime(memory, desktop), host: desktop.host?.connected === true,
        ready: desktop.canConnect === true, session: this.relay.hasSession(id), agent: memory.agent, droppedAt: memory.droppedAt, reconnected: memory.reconnected === true, bootMs: this.bootMs, settleMs: this.power.settleMs, hostConnectedAt: memory.hostConnectedAt ?? null, preparation: classifyHostPreparation(desktop), preparingMs: this.preparingMs, dropKind: memory.dropKind, lostMs: this.lostMs, restartMs: this.restartMs,
      });
      const key = `${verdict.state}:${verdict.reason}`;
      if (memory.key !== key) { memory.key = key; memory.revision = Math.max(memory.revision + 1, this.now()); }
      if (desktop.powerState === 'stopped') { const away = memory.droppedAt !== null; memory.droppedAt = null; memory.agent = null; memory.probe = null; if (away) this.save(); }
      return { ...desktop, vmState: verdict.state, vmStateReason: verdict.reason, vmStateRevision: memory.revision, ...(verdict.reason === 'windows_not_responding' ? { powerCanCycle: true } : {}) };
    });
  }
  close() { this.closed = true; this.watches.clear(); this.follows.clear(); }
}
