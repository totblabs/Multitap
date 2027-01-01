import { connectionStands, sealedConnection } from './proxmox-connections.mjs';

// A registered desktop is bound to the node and VM ID it was approved on
// (host-requests.mjs) and every Proxmox read uses that exact place. A
// migration or HA recovery moves the VM to another node, and a backup restored
// to a new VM ID gives it another number; the desktop then showed unknown and
// power and Console failed. This finds such a VM again by the SMBIOS UUID the
// desktop recorded at approval (the server finds a
// VM by its unique ID) and moves the desktop row to it, keeping the row,
// its assignments, permissions and Host registration (store.mjs
// relocateRegisteredVm, audited as desktop_vm_relocated).
//
// Bounded like the request lookup (host-vm-lookup.mjs):
// - only after an exact read failed as if the VM was not there (the codes
//   below) or found another machine under its number (the VM was moved and the
//   number given away: that desktop stays quarantined until it is found),
//   never for an unreachable Proxmox;
// - under another number only to a VM that is on. One that is off may be a
//   restored copy that is the only VM left with the UUID, and a desktop that
//   went there by itself would switch the copy on; the administrator decides
//   (vm-link.mjs). The same number on another node is the same VM, on or off;
// - only for a desktop with a recorded Proxmox UUID (pve_machine_uuid);
// - at most once per desktop per minIntervalMs, and after a lookup that did
//   not find it, ambiguous or not, again no sooner than retryMs (an explicit
//   administrator refresh passes `force` and waits the minute only). A number
//   that another machine has needs every VM read each time: always retryMs;
// - one lookup at a time per Proxmox connection, each limited to scanMs and maxVms config reads, and only in the Proxmox
//   the desktop belongs to: a VM found in another one may be a restored copy (an administrator moves it there);
// - callers wait at most their own deadline (waitMs or their signal); a
//   lookup they stopped waiting for still finishes and updates the row.
// That a lookup found the VM nowhere is kept until the next one ends or the VM
// answers at its place again: the exact read of a VM that is gone fails like
// that of one Proxmox cannot read now, and this tells them apart (told).
// Proxmox answers a config read of a VM that is not on the asked node with an
// HTTP error (proxmox_request_failed); a template there reads as
// proxmox_vm_not_found (proxmox.mjs _registeredTarget).
export const relocatableErrors = new Set(['proxmox_request_failed', 'proxmox_vm_not_found']);
// Another machine answered under the desktop's number.
const reusedError = 'proxmox_machine_uuid_mismatch';

// The registration a lookup was about.
const placeOf = target => target.conn + ':' + target.node + ':' + target.vmid + ':' + target.expectedUuid;
const sleep = ms => new Promise(resolve => { const timer = setTimeout(resolve, ms); timer.unref?.(); });

export class VmRelocation {
  constructor({ store, proxmox, now = Date.now, minIntervalMs = 60000, retryMs = 600000, scanMs = 15000, maxVms = 1000, actor = 'server', twins = null } = {}) {
    Object.assign(this, { store, proxmox, now, minIntervalMs, retryMs, scanMs, maxVms, actor, twins });
    this.attempts = new Map(); // desktopId -> { at, retryAfter }
    this.missing = new Map(); // desktopId -> placeOf the registration the last lookup that ended found nowhere
    this.running = new Map(); // connection -> the lookup under way there
  }
  // Another address was saved for this connection: what lookups at the old one found says nothing about it.
  forget(conn) {
    for (const { desktop_id: id } of this.store.db.prepare('SELECT id AS desktop_id FROM desktops WHERE pve_conn=?').all(conn)) { this.attempts.delete(id); this.missing.delete(id); }
  }
  // This desktop stands somewhere else now, or is gone (vm-link.mjs).
  forgetDesktop(desktopId) { this.attempts.delete(desktopId); this.missing.delete(desktopId); }
  due(desktopId, now, force) {
    const last = this.attempts.get(desktopId);
    return !last || now - last.at >= (force ? this.minIntervalMs : Math.max(this.minIntervalMs, last.retryAfter));
  }
  // conn: the connection of all of them, config and revision: its settings (proxmox-connections.mjs).
  // failed: registered targets (store.registeredVmTargets rows) with the
  // `error` code of their failed exact read. Returns
  // [{ desktopId, state, from, to? }] for the desktops looked up by this call
  // (or by the lookup it joined); state is moved, present, replaced, off,
  // ambiguous, not_found, conflict, changed or unavailable.
  async relocate(conn, config, failed, { revision = sealedConnection(this.store, conn), signal, waitMs = Infinity, force = false } = {}) {
    if (typeof this.proxmox?.locateMachines !== 'function' || !Array.isArray(failed) || !revision) return [];
    if (failed.some(target => target?.conn !== conn)) throw Error('invalid_proxmox_relocation');
    const ids = new Set(failed.map(target => target?.desktopId)), running = this.running.get(conn);
    if (running) return this.wait(running, { signal, waitMs }).then(results => (results ?? []).filter(result => ids.has(result.desktopId)));
    const now = this.now();
    for (const [id, last] of this.attempts) if (now - last.at >= Math.max(this.minIntervalMs, last.retryAfter)) this.attempts.delete(id);
    const seen = new Set();
    // Two desktops that changed their numbers go together or not at all, and every VM is read for the one that is due anyway.
    const everything = failed.some(target => target?.error === reusedError && this.due(target.desktopId, now, force));
    const wanted = failed.filter(target => {
      if (!target || !(relocatableErrors.has(target.error) || target.error === reusedError) || typeof target.desktopId !== 'string' || seen.has(target.vmid) || !(everything || this.due(target.desktopId, now, force))) return false;
      const recorded = this.store.db.prepare("SELECT pve_machine_uuid FROM desktops WHERE id=? AND kind='vm' AND pve_conn=? AND pve_node=? AND pve_vmid=?").get(target.desktopId, conn, target.node, target.vmid)?.pve_machine_uuid;
      if (typeof recorded !== 'string' || recorded.toLowerCase() !== target.expectedUuid) return false;
      seen.add(target.vmid); return true;
    });
    if (!wanted.length) return [];
    for (const target of wanted) this.attempts.set(target.desktopId, { at: now, retryAfter: 0 });
    const promise = this.run(conn, config, revision, wanted).finally(() => { if (this.running.get(conn) === promise) this.running.delete(conn); });
    this.running.set(conn, promise);
    promise.catch(() => {});
    return this.wait(promise, { signal, waitMs });
  }
  async wait(promise, { signal, waitMs }) {
    const stops = [promise];
    if (Number.isFinite(waitMs)) stops.push(sleep(Math.max(0, waitMs)).then(() => null));
    if (signal) stops.push(new Promise(resolve => { if (signal.aborted) resolve(null); else signal.addEventListener('abort', () => resolve(null), { once: true }); }));
    try { return (await Promise.race(stops)) ?? []; } catch { return []; }
  }
  async run(conn, config, revision, wanted) {
    const from = target => ({ node: target.node, vmid: target.vmid });
    let found;
    try {
      found = await this.proxmox.locateMachines(config, wanted.map(({ node, vmid, expectedUuid, error }) => ({ node, vmid, expectedUuid, ...(error === reusedError ? { reused: true } : {}) })), { signal: AbortSignal.timeout(this.scanMs), maxVms: this.maxVms });
      if (!Array.isArray(found) || found.length !== wanted.length) throw new Error('invalid_relocation');
    } catch { found = wanted.map(() => ({ state: 'unavailable' })); }
    const settingsChanged = !connectionStands(this.store, conn, revision);
    // What the old settings found says nothing about these: no note, no wait, no move.
    if (settingsChanged) return wanted.map(target => ({ desktopId: target.desktopId, state: 'unavailable', from: from(target) }));
    const states = wanted.map((target, index) => {
      const result = found[index];
      if (!['moved', 'present', 'replaced', 'ambiguous', 'not_found'].includes(result?.state)) return 'unavailable';
      return result.state === 'moved' && result.vmid !== target.vmid && result.status !== 'running' ? 'off' : result.state;
    });
    const moving = [...wanted.keys()].filter(index => states[index] === 'moved');
    if (moving.length) {
      let done; try { done = this.store.relocateRegisteredVms(moving.map(index => ({ target: wanted[index], to: { node: found[index].node, vmid: found[index].vmid } })), this.actor, this.now()); } catch { done = moving.map(() => 'unavailable'); }
      moving.forEach((index, k) => { states[index] = done[k]; });
    }
    return wanted.map((target, index) => {
      const result = found[index], state = states[index];
      // A full lookup that did not place the VM is not repeated every minute.
      if (['ambiguous', 'not_found', 'conflict', 'off', 'replaced'].includes(state) || (state === 'unavailable' && target.error === reusedError)) this.attempts.set(target.desktopId, { at: this.now(), retryAfter: this.retryMs });
      if (state === 'not_found') this.missing.set(target.desktopId, placeOf(target)); else this.missing.delete(target.desktopId);
      return { desktopId: target.desktopId, state, from: from(target), ...(state === 'moved' ? { to: { node: result.node, vmid: result.vmid } } : {}) };
    });
  }
  // One registered VM's exact read as it is kept and shown: when it failed as
  // if the VM was not there and the last lookup found it nowhere, that is why.
  told(target, vm) {
    if (vm?.node !== target.node || vm.vmid !== target.vmid) return vm;
    if (vm.powerError === undefined) { this.missing.delete(target.desktopId); return vm; }
    return relocatableErrors.has(vm.powerError) && this.missing.get(target.desktopId) === placeOf(target) ? { ...vm, powerError: 'proxmox_vm_not_found' } : vm;
  }
  // One desktop whose exact read at `from` failed with `error`: its new place
  // when it was moved (by this lookup or one that finished meanwhile), else
  // null. Callers read the VM again there and re-check its identity.
  async relocateDesktop(conn, config, desktopId, from, error, options = {}) {
    const target = this.store.registeredVmTargets(conn).find(value => value.desktopId === desktopId);
    if (!target || !relocatableErrors.has(error)) return null;
    if (target.node !== from?.node || target.vmid !== from?.vmid) return { node: target.node, vmid: target.vmid };
    const result = (await this.relocate(conn, config, [{ ...target, error }], options)).find(value => value.desktopId === desktopId);
    return result?.state === 'moved' ? result.to : null;
  }
}

// The registered inventory of one Proxmox connection (conn, its config and revision, targets: store.registeredVmTargets(conn)),
// read with relocation: reads every target, looks up
// the ones that failed as missing, and reads the moved ones again at their new
// place. Returns the registered targets the result belongs to (they changed
// when a desktop moved), the observations in that order, and the relocations.
// signal: the caller's deadline; what it leaves unread is reported unreachable.
// known: as proxmox.inventory takes it.
export async function readRegisteredInventory({ proxmox, relocation, store, conn, config, revision, targets, enrich, waitMs = Infinity, force = false, signal, known = false }) {
  const read = list => list.length ? proxmox.inventory(config, { ...(enrich === undefined ? {} : { enrich }), ...(signal ? { signal } : {}), ...(known ? { known } : {}), targets: list.map(({ node, vmid, expectedUuid }) => ({ node, vmid, expectedUuid })) }) : Promise.resolve([]);
  const vms = await read(targets);
  if (!relocation || !Array.isArray(vms) || vms.length !== targets.length) return { targets, vms, relocations: [] };
  const told = (list, rows) => list.map((target, index) => { relocation.twins?.seen(target, rows[index]); return relocation.told(target, rows[index]); });
  const failed = targets.map((target, index) => ({ ...target, error: vms[index]?.node === target.node && vms[index]?.vmid === target.vmid ? vms[index].powerError : undefined }))
    .filter(target => relocatableErrors.has(target.error) || target.error === reusedError);
  if (!failed.length) return { targets, vms: told(targets, vms), relocations: [] };
  const relocations = await relocation.relocate(conn, config, failed, { revision, waitMs, force, ...(signal ? { signal } : {}) });
  if (!relocations.some(result => result.state === 'moved')) return { targets, vms: told(targets, vms), relocations };
  const key = target => JSON.stringify(target), previous = new Map(targets.map((target, index) => [key(target), vms[index]]));
  const next = store.registeredVmTargets(conn), reread = next.filter(target => !previous.has(key(target)));
  const fresh = await read(reread);
  if (!Array.isArray(fresh) || fresh.length !== reread.length) return { targets: next, vms: fresh, relocations };
  const fetched = new Map(reread.map((target, index) => [key(target), fresh[index]]));
  return { targets: next, vms: told(next, next.map(target => previous.get(key(target)) ?? fetched.get(key(target)))), relocations };
}
