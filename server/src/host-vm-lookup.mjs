import { HttpError } from './errors.mjs';
import { openConnection, sealedConnection, usedConnections } from './proxmox-connections.mjs';

// Which Proxmox VM does a pending Host request come from? A request carries
// the machine's SMBIOS UUID, and Proxmox knows every VM's UUID, so the
// administrator does not have to type node and VM ID for a VM that never had
// a Host.
//
// Requests are unauthenticated claims, so their number must not decide how
// much Proxmox is asked. The unit of work is therefore one snapshot of the
// whole cluster (Proxmox.machineIndex: one resource listing, then one config
// read per VM, four at a time, capped by maxVms and scanMs) that answers every
// request at once:
// - at most one read runs at a time and the next one starts no sooner than
//   minIntervalMs after the last, whatever the number of requests or UUIDs;
// - a read happens only while an administrator is looking at a request that
//   the desktops table cannot place (refresh is called from the console's
//   request list, never from the Host-facing routes);
// - a UUID that a complete snapshot taken after its request did not contain
//   is not looked up again until the snapshot ages out (maxAgeMs);
// - an administrator who looks for one desktop now ("Proxmox에서 찾기") is told
//   what Proxmox says now: a read older than freshMs is done again.
// A snapshot only suggests. Approval still reads the one VM again
// (machineIdentity with expectedUuid) and keeps every other guard.
//
// This is one Proxmox. VmLookup below asks every one that is used.
export class HostVmLookup {
  constructor({ proxmox, now = Date.now, minIntervalMs = 15000, freshMs = 5000, maxAgeMs = 60000, keepMs = 600000, scanMs = 20000, maxVms = 1000 } = {}) {
    Object.assign(this, { proxmox, now, minIntervalMs, freshMs, maxAgeMs, keepMs, scanMs, maxVms });
    this.snapshot = null; this.running = null; this.lastStartedAt = null;
  }
  // The snapshot of these exact Proxmox settings, while it may still be shown.
  current(revision) {
    const value = this.snapshot;
    return value && value.revision === revision && this.now() - value.startedAt <= this.keepMs ? value : null;
  }
  // wanted: [{ uuid, createdAt, since }] of the requests that need placing (since: see view). fresh: the administrator asks
  // now. Returns the running read to wait for, or null when none is needed or allowed now.
  refresh(revision, config, wanted, fresh = false) {
    if (this.running) return this.running.revision === revision ? this.running.promise : null;
    if (!Array.isArray(wanted) || !wanted.length) return null;
    const now = this.now(), snapshot = this.current(revision);
    if (this.lastStartedAt !== null && now - this.lastStartedAt < (fresh ? Math.min(this.freshMs, this.minIntervalMs) : this.minIntervalMs)) return null;
    if (!fresh && snapshot && snapshot.errorCode === null && now - snapshot.startedAt < this.maxAgeMs &&
        !wanted.some(({ uuid, createdAt, since }) => snapshot.machines.has(uuid) ? since > snapshot.startedAt && snapshot.machines.get(uuid).every(vm => vm.status === 'stopped') : createdAt > snapshot.startedAt)) return null;
    this.lastStartedAt = now;
    const promise = (async () => {
      let next;
      try {
        if (typeof this.proxmox?.machineIndex !== 'function') throw new HttpError(503, 'proxmox_lookup_unavailable');
        const result = await this.proxmox.machineIndex(config, { signal: AbortSignal.timeout(this.scanMs), maxVms: this.maxVms });
        if (!(result?.machines instanceof Map) || !Number.isSafeInteger(result.unread) || result.unread < 0) throw new HttpError(502, 'proxmox_invalid_response');
        next = { revision, startedAt: now, machines: result.machines, unread: result.unread, scoped: result.scoped === true, errorCode: null };
      } catch (error) {
        next = { revision, startedAt: now, machines: new Map(), unread: 0, errorCode: error instanceof HttpError ? error.code : 'proxmox_unreachable' };
      }
      this.snapshot = next; this.running = null;
    })();
    this.running = { revision, promise };
    return promise;
  }
  // matched: exactly one VM carries the UUID. ambiguous: several do (a restored
  // copy keeps its UUID), so nothing is suggested. not_found: a complete read
  // taken after the request did not contain it. unavailable: Proxmox could not
  // be read (or not completely, or the token sees only some of the VMs: then the
  // VM may be one of the others). searching: no answer yet. copy: the one VM
  // that carries the UUID was off while the Host that asks was up, so it is not
  // that machine but a copy of it, or the other way round.
  // alive: { since, at } when that Host is being heard now, without a pause
  // since `since` and last at `at`; null when it is not.
  view(revision, uuid, createdAt, alive = null) {
    const snapshot = this.current(revision);
    if (!snapshot) return { state: 'searching' };
    const found = snapshot.machines.get(uuid) ?? [];
    if (found.length === 1 && found[0].status === 'stopped' && alive) return alive.since <= snapshot.startedAt && alive.at >= snapshot.startedAt ? { state: 'copy', vm: { node: found[0].node, vmid: found[0].vmid, name: found[0].name } } : { state: 'searching' };
    if (found.length === 1) return { state: 'matched', vm: { node: found[0].node, vmid: found[0].vmid, name: found[0].name } };
    if (found.length > 1) return { state: 'ambiguous', count: found.length };
    if (snapshot.errorCode !== null) return { state: 'unavailable', errorCode: snapshot.errorCode };
    // The request is newer than the read (its VM may be, too): the next read decides.
    if (createdAt > snapshot.startedAt) return { state: 'searching' };
    if (snapshot.scoped) return { state: 'unavailable', errorCode: 'proxmox_permission_denied' };
    return snapshot.unread ? { state: 'unavailable', errorCode: 'proxmox_lookup_incomplete' } : { state: 'not_found' };
  }
  // Every VM that carries the UUID, when the last read of the cluster was complete and the token sees every VM; else null.
  places(revision, uuid) {
    const snapshot = this.current(revision);
    return snapshot && snapshot.errorCode === null && !snapshot.unread && !snapshot.scoped ? snapshot.machines.get(uuid) ?? [] : null;
  }
}

// The same question to every Proxmox that is used (docs/design-multi-proxmox.md chapter 4). Each has its own snapshot, its own
// pause between two reads and its own failure, so one that is dead says so and holds up nothing that the others say. The
// answer names the connection of every place: a VM number, and a node, mean nothing without it. A connection that is switched
// off is neither read nor counted as unread.
export class VmLookup {
  constructor({ store, vault, proxmox, now = Date.now, ...options } = {}) {
    Object.assign(this, { store, vault, proxmox, now, options });
    this.readers = new Map(); // connection -> its HostVmLookup
    this.sealed = new Map(); // connection -> the settings that cannot be opened (a backup without its key)
  }
  reader(n) {
    if (!this.readers.has(n)) this.readers.set(n, new HostVmLookup({ proxmox: this.proxmox, now: this.now, ...this.options }));
    return this.readers.get(n);
  }
  // [{ n, name, revision, snapshot, errorCode }] of every used connection: what the last read of it with the present settings
  // says (null: none yet), and why that is not all of it.
  used() {
    return usedConnections(this.store).map(({ n, name }) => {
      const revision = sealedConnection(this.store, n), closed = this.sealed.get(n) === revision, snapshot = closed ? null : this.reader(n).current(revision);
      return { n, name, revision, snapshot, errorCode: closed ? 'proxmox_settings_unreadable' : snapshot?.errorCode ?? (snapshot?.scoped ? 'proxmox_permission_denied' : snapshot?.unread ? 'proxmox_lookup_incomplete' : null) };
    });
  }
  // Starts what may be read now. Returns what is worth waiting for, or null. One of several that did not answer the last
  // time is read beside the others, and nobody waits for it again. of: only that connection is waited for. fresh: see HostVmLookup.
  refresh(wanted, { of = null, fresh = false } = {}) {
    const used = this.used(), running = [];
    for (const { n, revision, snapshot } of used) {
      let config; try { config = openConnection(this, n).value; this.sealed.delete(n); } catch (error) { if (error.code === 'proxmox_settings_unreadable') this.sealed.set(n, revision); continue; }
      const read = this.reader(n).refresh(revision, config, wanted, fresh);
      if (read && (of === null || of === n) && (used.length === 1 || !snapshot?.errorCode)) running.push(read);
    }
    return running.length ? Promise.all(running) : null;
  }
  // HostVmLookup.view over all of them, with `unread` in every state: the connections that were not read, or not completely.
  // not_found needs all of them read; a place that was found does not (the administrator sees what was not read). While one
  // has not said anything yet it is 'searching'. ambiguous has `places`; copy: that VM is off and the Host that asks is on.
  view(uuid, createdAt, alive = null) {
    const used = this.used(), places = [], unread = used.filter(({ errorCode }) => errorCode).map(({ n, name, errorCode }) => ({ connection: n, name, errorCode }));
    let older = false, doubtful = 0;
    for (const { n, name, snapshot } of used) {
      const found = snapshot?.machines.get(uuid) ?? [];
      if (snapshot && !found.length && snapshot.errorCode === null && createdAt > snapshot.startedAt) older = true;
      for (const vm of found) {
        const copy = vm.status === 'stopped' && !!alive;
        if (copy && !(alive.since <= snapshot.startedAt && alive.at >= snapshot.startedAt)) doubtful++;
        places.push({ connection: n, connectionName: name, node: vm.node, vmid: vm.vmid, vmName: vm.name ?? null, status: vm.status ?? 'unknown', copy });
      }
    }
    const vm = places[0] && { connection: places[0].connection, connectionName: places[0].connectionName, node: places[0].node, vmid: places[0].vmid, name: places[0].vmName };
    if (!used.length) return { state: 'unavailable', errorCode: 'proxmox_not_configured', unread };
    if (used.some(({ snapshot, errorCode }) => !snapshot && !errorCode)) return { state: 'searching', unread };
    if (!places.length) return older ? { state: 'searching', unread } : unread.length ? { state: 'unavailable', errorCode: unread[0].errorCode, unread } : { state: 'not_found', unread };
    if (places.every(place => place.copy)) return doubtful ? { state: 'searching', unread } : { state: 'copy', vm, ...(places.length > 1 ? { places } : {}), unread };
    return places.length === 1 ? { state: 'matched', vm, unread } : { state: 'ambiguous', count: places.length, places, unread };
  }
  // Every VM with this UUID that the last reads found, complete or not.
  carriers(uuid) {
    return this.used().flatMap(({ n, name, snapshot }) => (snapshot?.machines.get(uuid) ?? []).map(vm => ({ connection: n, connectionName: name, node: vm.node, vmid: vm.vmid, vmName: vm.name ?? null, status: vm.status ?? 'unknown' })));
  }
  // Every VM of one connection that carries the UUID, when its last read was complete and the token sees every VM; else null.
  places(n, uuid) { return this.readers.get(n)?.places(sealedConnection(this.store, n), uuid) ?? null; }
  // What the last read says about a desktop's own VM, for a machine that was found somewhere else: there | copy (off, while
  // the Host that asks is on) | gone | unread (nobody knows, or its Proxmox is not used).
  stands({ pve_conn: n }, uuid, alive = null) {
    const own = this.used().find(value => value.n === n); if (!own?.snapshot) return 'unread';
    const found = own.snapshot.machines.get(uuid) ?? [];
    // Also under another number there: that is where the desktop goes (vm-relocate.mjs), not to another Proxmox.
    if (found.length) return found.every(vm => vm.status === 'stopped') && alive ? 'copy' : 'there';
    return own.errorCode ? 'unread' : 'gone';
  }
}
