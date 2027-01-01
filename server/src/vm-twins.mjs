// An original and its restored copy that run at the same time (V4 of docs/design-multi-proxmox.md chapter 5). Both have the
// same Host registration and the same SMBIOS UUID, so this server cannot tell them apart and nothing can prevent it: whoever
// comes first keeps the desktop, and when that one falls silent the other takes its place. Two things give them away, and both
// are recorded for the administrator, once a day for a desktop:
// - desktop_second_host: a Host with the same registration goes on dialling while the first one is there and answers. A
//   channel that is only half dead does not last that long: it is asked at once and replaced (relay.mjs hostRedial), or ends
//   with the heartbeat (at most 30 s).
// - desktop_host_on_vm_off: the Host is connected while Proxmox says that its VM is off. That Host runs somewhere else: the VM
//   was moved to another Proxmox, or a copy of it runs. Turning this one on would make two of them: the console says so, and
//   the start is refused (power.mjs, which asks the Host itself).
export class VmTwins {
  constructor({ store, hostOnline = () => false, now = Date.now, lastsMs = 60000, againMs = 86400000 }) {
    Object.assign(this, { store, hostOnline, now, lastsMs, againMs });
    this.refusals = new WeakMap(); // the channel that stays -> when a second Host was refused first
    this.off = new Map(); // desktop id -> { place, since, run, at }: readings in a row that say off while the Host was there: the first,
    // the first of those without a long pause between them, the last
    this.told = new Map(); // event and desktop id -> when it was recorded
  }
  record(event, desktopId) {
    const key = event + ':' + desktopId, now = this.now();
    for (const [other, at] of this.told) if (now - at >= this.againMs) this.told.delete(other);
    if (this.told.has(key)) return;
    this.told.set(key, now); this.store.audit(event, 'server', desktopId, now);
  }
  // relay.mjs: a Host was refused because this channel of the same registration stays.
  refused(held) {
    const now = this.now(), since = this.refusals.get(held);
    if (since === undefined) this.refusals.set(held, now);
    else if (now - since >= this.lastsMs) this.record('desktop_second_host', held.identity.desktop_id);
  }
  // vm-relocate.mjs: what Proxmox said of a registered VM (a store.registeredVmTargets row) in its place.
  seen(target, vm) {
    const place = `${target.conn}:${target.node}:${target.vmid}`, now = this.now(), before = this.off.get(target.desktopId);
    if (vm?.powerError !== undefined || vm?.status !== 'stopped' || !this.hostOnline(target.desktopId)) { this.off.delete(target.desktopId); return; }
    if (before?.place !== place) { this.off.set(target.desktopId, { place, since: now, run: now, at: now }); return; }
    // Nobody looked for a while: what was between two readings that far apart is not known.
    if (!(now - before.at >= 0 && now - before.at <= 2 * this.lastsMs)) before.run = now;
    before.at = now;
    if (now - before.since >= this.lastsMs) this.record('desktop_host_on_vm_off', target.desktopId);
  }
  // It was linked to the VM that runs (vm-link.mjs): what was read at its old place says nothing about the new one.
  moved(desktopId) { this.off.delete(desktopId); }
  // The Host of this desktop has been there for a minute and more while its VM was off, and still is. (One whose VM was just shut
  // down is heard for at most the 30 s of the heartbeat.)
  elsewhere(desktopId) { const entry = this.off.get(desktopId); return !!entry && entry.at - entry.run >= this.lastsMs && this.now() - entry.at <= 2 * this.lastsMs && this.hostOnline(desktopId); }
}
