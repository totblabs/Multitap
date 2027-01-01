import { randomUUID } from 'node:crypto';
import { HttpError, fields } from './errors.mjs';
import { newToken, tokenHash, text } from './security.mjs';
import { addPcDesktop, joinDesktop, nowThisMachine, pcDesktop, previousDesktop, vmDesktops } from './desktop-kind.mjs';
import { openConnection, sealedConnection, usedConnections } from './proxmox-connections.mjs';

// An old/manual pc row alone is never authority. Only the exact Host approved
// through its visible request code can authenticate, be assigned or connect.
export const approvedPcSql = `d.kind='pc' AND d.pve_vmid IS NULL AND d.enabled=1 AND EXISTS (
  SELECT 1 FROM local_pc_approvals lp JOIN hosts ph ON ph.id=lp.host_id
  WHERE lp.desktop_id=d.id AND ph.desktop_id=d.id AND ph.revoked=0
    AND lower(ph.machine_uuid)=lp.machine_uuid)`;
export const availableDesktopSql = `((d.kind='vm' AND d.pve_vmid IS NOT NULL AND d.pve_available=1) OR (${approvedPcSql}))`;
const pcId = /^pc-[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/, vmId = /^pve-[0-9]{1,12}$/;
export function localPcCapabilities(capabilities) {
  const { streamProfileProtocol: _console, streamProfileTracksProtocol: _tracks, streamProfileViewportProtocol: _viewport, ...remaining } = capabilities;
  return remaining;
}

// Proxmox does not show the machine running as a VM: it was not read, has no
// such VM, or the VM is off while the machine that asks is on. Only then does
// a VM desktop go on as a local PC (docs/design-multi-proxmox.md, 6.4).
const noVm = ['unavailable', 'not_found', 'copy'];
// What this server already has for the machine: its local PC, its VM desktops.
// A local PC is the desktop that stays; without one the VM desktop becomes it.
// previous: the desktop an administrator says it was before (desktop-kind.mjs vmDesktops).
const registered = (requests, row, previous = null) => {
  const pc = pcDesktop(requests.store, row.machine_uuid, previous), vms = vmDesktops(requests.store, row.machine_uuid, null, previous);
  return { pc, vms, all: [pc, ...vms].filter(Boolean), stays: pc ?? vms[0] ?? null };
};

// lookup: where Proxmox places the machine (HostRequests.vmLookup). A machine
// that Proxmox itself lists as a VM is not offered as a local PC either.
// existing*: the desktop this approval would go on with. joins: the names of the
// others of this machine, whose people it takes over as well.
export function pcRegistration(requests, row, lookup = null) {
  const { vms, all, stays } = registered(requests, row);
  const isVm = vms.length ? !noVm.includes(lookup?.state) : ['matched', 'ambiguous'].includes(lookup?.state);
  const reason = isVm ? 'host_request_matches_vm' : all.some(desktop => requests.another(desktop, row)) ? 'local_pc_uuid_shared' : requests.codeHosts.has(row.id) ? null : 'host_request_code_required';
  return { allowed: reason === null, reason, ...(stays && (stays.kind === 'pc' || !isVm) ? { existingDesktopId: stays.id, existingName: stays.name, existingKind: stays.kind } : {}),
    ...(!isVm && all.length > 1 ? { joins: all.filter(desktop => desktop !== stays).map(desktop => desktop.name) } : {}) };
}

export async function approveLocalPc(requests, id, input, authorize) {
  requests.commissioned();
  fields(input, ['name', 'acknowledgeCode', 'acknowledgeUnlinked', 'replaceExisting', 'desktopId', 'previousDesktopId']);
  if (input.acknowledgeUnlinked !== true) throw new HttpError(400, 'local_pc_unlinked_confirmation_required');
  if (input.acknowledgeCode !== true || (input.replaceExisting !== undefined && typeof input.replaceExisting !== 'boolean') ||
      (input.desktopId !== undefined && (typeof input.desktopId !== 'string' || !(pcId.test(input.desktopId) || vmId.test(input.desktopId)))) ||
      (input.previousDesktopId !== undefined && (typeof input.previousDesktopId !== 'string' || !(pcId.test(input.previousDesktopId) || vmId.test(input.previousDesktopId)) || input.desktopId !== undefined))) throw new HttpError(400, 'invalid_local_pc_approval');
  let name; try { name = text(input.name, 80); } catch { throw new HttpError(400, 'invalid_local_pc_name'); }
  authorize(); const first = requests.request(id);
  if (!requests.codeHosts.has(id)) throw new HttpError(409, 'host_request_code_required');
  requests.assertSingleClaim(first, true);
  // desktopId names the desktop that goes on: a local PC keeps its id, a VM gets a new one.
  // previousDesktopId does the same with a desktop that had another UUID: the administrator says that it was this machine.
  const previous = input.previousDesktopId ?? null, goesOn = input.desktopId ?? previous ?? undefined;
  const wasVm = vmId.test(goesOn ?? ''), target = goesOn === undefined || wasVm ? `pc-${id}` : goesOn, replacing = input.replaceExisting === true || previous !== null;
  const repeated = requests.approved(first, target, replacing); if (repeated) return repeated;
  if (first.status !== 'pending') throw new HttpError(409, 'host_request_' + first.status);
  // No Proxmox runs this machine as a VM: that is said by all of them, so none may change or be added in between.
  const connections = () => JSON.stringify(usedConnections(requests.store).map(({ n }) => [n, sealedConnection(requests.store, n)])), revision = connections();
  authorize(); requests.commissioned();
  // The desktops this machine has, once they are the ones the administrator named.
  const named = () => {
    const found = registered(requests, first, previous), { pc, vms, all, stays } = found;
    if (previous !== null) {
      if (previousDesktop(requests.store, previous).host_id && requests.hostOnline(previous)) throw new HttpError(409, 'host_request_previous_online');
      if (all.some(desktop => desktop.id !== previous)) throw new HttpError(409, 'host_request_same_desktop_required');
    }
    if (vms.length && previous === null ? !noVm.includes(requests.vmLookup(first, vms).state) : requests.liveVm(first)) throw new HttpError(409, 'host_request_matches_vm');
    if (all.some(desktop => requests.another(desktop, first))) throw new HttpError(409, 'local_pc_uuid_shared');
    if (stays && (!replacing || goesOn !== stays.id)) throw new HttpError(409, pc ? 'local_pc_already_registered' : 'host_request_same_desktop_required');
    if (!stays && (replacing || goesOn !== undefined)) throw new HttpError(409, 'local_pc_registration_changed');
    return { ...found, key: JSON.stringify(all.map(desktop => [desktop.id, desktop.pve_vmid, desktop.pve_node, desktop.host_id])) };
  };
  const before = named();
  // What the list showed may be a minute old: a VM that Proxmox runs in its place right now stays a VM.
  for (const vm of before.vms) if (vm.id !== previous && await runningThere(requests, first, vm)) throw new HttpError(409, 'host_request_matches_vm');
  const gone = [], result = requests.store.transaction(() => {
    const actor = authorize(), now = requests.now(), row = requests.request(id), { store, vault } = requests;
    if (connections() !== revision) throw new HttpError(409, 'proxmox_settings_changed');
    const again = requests.approved(row, target, replacing); if (again) return again;
    if (row.status !== 'pending' || row.expires_at <= now) throw new HttpError(409, 'host_request_conflict');
    if (!requests.codeHosts.has(id)) throw new HttpError(409, 'host_request_code_required');
    requests.assertSingleClaim(row, true, now);
    if (['key_hash','machine_uuid','hostname','version','created_at','expires_at'].some(key => row[key] !== first[key])) throw new HttpError(409, 'host_request_conflict');
    const { pc, vms, key } = named(); if (key !== before.key) throw new HttpError(409, 'local_pc_registration_changed');
    if (!pc && store.db.prepare('SELECT 1 FROM desktops WHERE id=?').get(target)) throw new HttpError(409, 'local_pc_registration_changed');
    for (const vm of vms) requests.assertIdle(vm.id);
    if (previous !== null) { requests.assertIdle(previous); nowThisMachine(store, previous, row.machine_uuid, actor, now); }
    if (!pc) addPcDesktop(store, target, name, now);
    vms.forEach((vm, index) => { joinDesktop({ store, vault }, vm.id, target, { take: index === 0 && !pc, actor, now }); gone.push(vm.id); });
    store.db.prepare('UPDATE desktops SET name=?,enabled=1 WHERE id=?').run(name, target);
    const hostId = randomUUID(), hostToken = newToken(), credentials = { hostId, hostToken, desktopId: target };
    const sealed = vault.seal({ kind: 'host-request-v1', requestId: id, credentials });
    store.db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE desktop_id=? AND status='approved'").run(target);
    // A desktop is found here by its machine UUID, so a replacement is always the
    // same machine and keeps its assignments; a removed PC lost them at removal.
    store.replacingHost(target, row.machine_uuid, actor, now);
    store.db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(target);
    store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(hostId, target, tokenHash(hostToken), row.hostname, row.machine_uuid, row.version, now);
    store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?) ON CONFLICT(desktop_id) DO UPDATE SET host_id=excluded.host_id,machine_uuid=excluded.machine_uuid,approved_at=excluded.approved_at,actor=excluded.actor').run(target, hostId, row.machine_uuid, now, actor);
    store.db.prepare("UPDATE host_requests SET status='approved',desktop_id=?,host_id=?,credentials_sealed=?,decision_actor=?,decided_at=?,replace_existing=? WHERE id=? AND status='pending'").run(target, hostId, sealed, actor, now, replacing ? 1 : 0, id);
    store.audit('local_pc_approved', actor, target, now); store.audit('host_enrolled', hostId, target, now);
    return { ok: true, requestId: id, status: 'approved', desktopId: target };
  });
  requests.changed(gone); return result;
}
async function runningThere(requests, row, vm) {
  let config; try { config = openConnection(requests, vm.pve_conn).value; await requests.proxmox.machineIdentity(config, vm.pve_vmid, { node: vm.pve_node, expectedUuid: row.machine_uuid }); } catch { return false; }
  // The VM is there. Off, while the Host that asks is on, it is a copy (host-requests.mjs assertNoCopy).
  try { await requests.assertNoCopy(row, config, vm.pve_node, vm.pve_vmid); return true; } catch (error) { return error.code !== 'host_request_vm_stopped'; }
}
