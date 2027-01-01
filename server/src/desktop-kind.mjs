import { HttpError } from './errors.mjs';
import { desktopActivitySnapshot } from './activity.mjs';
import { connectionList } from './proxmox-connections.mjs';

// One machine is one desktop (docs/design-multi-proxmox.md, 4, 6.3 and 6.4).
// A local PC turns out to be a VM of the Proxmox connected later; a VM goes on
// as a local PC when its Proxmox is gone; a VM comes back under another number
// while its row is blocked. In each case the same machine must stay the same
// desktop: who it is assigned to, the permissions, favorites, groups, the
// registered Host and the connection history go with it, and nothing stays
// behind on a row nobody can use.
//
// The id changes with the kind: released Windows apps do not open a desktop
// whose id says PC (pc-...) and whose kind says VM. `former_id` tells newer
// apps which desktop it was. An id that was used once is not given again: the
// connection history of two years and what the apps remember are kept by id.

export const localPcDescription = '관리자가 승인한 로컬 PC';
const vmDescription = vmid => `Proxmox VM ${vmid}`;
const machineUuid = value => typeof value === 'string' && /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i.test(value) ? value.toLowerCase() : null;
const inTransaction = store => { if (!store.db.isTransaction) throw Error('transaction_required'); };

// --- ids ---------------------------------------------------------------------
// VM ids whose row was deleted. former_id names such an id only while that
// desktop exists, and the connection history only when somebody connected.
const retiredSetting = 'retired_desktop_ids';
const retired = store => { try { const list = JSON.parse(store.setting(retiredSetting) ?? '[]'); return Array.isArray(list) ? list : []; } catch { return []; } };
// The id of a desktop for a VM no row has. A desktop keeps its id when its VM
// moves to another number (vm-relocate.mjs), so pve-<vmid> can belong to
// another one; the new one then takes an id no VM number can have (Proxmox
// numbers have at most nine digits). Released apps accept pve- with at most
// twelve digits.
export function freeVmDesktopId(store, vmid) {
  const gone = new Set(retired(store));
  for (let k = 0; k < 100; k++) {
    const id = `pve-${k * 1e10 + vmid}`;
    if (!gone.has(id) && !store.db.prepare('SELECT 1 FROM desktops WHERE id=? OR former_id=? UNION ALL SELECT 1 FROM usage_connections WHERE desktop_id=? LIMIT 1').get(id, id, id)) return id;
  }
  throw new HttpError(409, 'desktop_changed');
}
// Deletes a desktop row whose people and records were moved or dropped.
function deleteRow(store, id) {
  if (id.startsWith('pve-')) store.keepSetting(retiredSetting, JSON.stringify([...new Set([...retired(store), id])]));
  store.qemuAgentOption.delete(id);
  store.db.prepare('DELETE FROM desktops WHERE id=?').run(id);
}
// A start meant for the old place must not turn on the machine at the new one
// (power.mjs late-start-v1), and how long the old Host was silent says nothing
// about the new one (vm-state.mjs).
function clearWaiting(store, id) {
  for (const key of ['vm_late_start', 'vm_away']) {
    let value = null; try { value = JSON.parse(store.setting(key) ?? 'null'); } catch { /* Unreadable: nothing of it is used. */ }
    if (value && typeof value === 'object' && Object.hasOwn(value, id)) { delete value[id]; store.keepSetting(key, JSON.stringify(value)); }
  }
}

// --- which desktops are this machine -------------------------------------------
// had_host: also one that was revoked; replacing it is asked for like replacing any other.
const hostColumns = 'h.id AS host_id,h.hostname AS host_name,h.last_seen_at AS host_seen_at,EXISTS(SELECT 1 FROM hosts r WHERE r.desktop_id=d.id) AS had_host';
// The VM desktops of this machine, whichever one has the place `at` ({ conn, vmid }: a number means a VM of one Proxmox
// only), and the one an administrator says it was before (`previous`, its id): that one counts as this machine.
export function vmDesktops(store, uuid, at = null, previous = null) {
  return store.db.prepare(`SELECT d.*,${hostColumns},lower(COALESCE(d.pve_machine_uuid,h.machine_uuid)) AS machine FROM desktops d LEFT JOIN hosts h ON h.desktop_id=d.id AND h.revoked=0
    WHERE d.kind='vm' AND d.pve_vmid IS NOT NULL AND (lower(COALESCE(d.pve_machine_uuid,h.machine_uuid))=? OR (d.pve_conn=? AND d.pve_vmid=?) OR d.id=?) ORDER BY h.id IS NULL,d.pve_conn,d.pve_vmid,d.id`).all(uuid, at?.conn ?? null, at?.vmid ?? null, previous)
    .map(row => ({ ...row, machine: previous !== null && row.id === previous ? uuid : machineUuid(row.machine) }));
}
export function pcDesktop(store, uuid, previous = null) {
  if (previous !== null) { const before = store.db.prepare(`SELECT d.*,${hostColumns} FROM desktops d LEFT JOIN hosts h ON h.desktop_id=d.id AND h.revoked=0 WHERE d.id=? AND d.kind='pc'`).get(previous); if (before) return before; }
  return store.db.prepare(`SELECT d.*,${hostColumns} FROM local_pc_approvals p JOIN desktops d ON d.id=p.desktop_id LEFT JOIN hosts h ON h.desktop_id=d.id AND h.revoked=0 WHERE p.machine_uuid=? AND d.kind='pc'`).get(uuid) ?? null;
}
// The desktop an administrator says a machine was before, with its registered Host.
export function previousDesktop(store, id) {
  const row = store.db.prepare(`SELECT d.*,${hostColumns} FROM desktops d LEFT JOIN hosts h ON h.desktop_id=d.id AND h.revoked=0 WHERE d.id=? AND (d.kind='pc' OR d.pve_vmid IS NOT NULL)`).get(id);
  if (!row) throw new HttpError(404, 'desktop_not_found');
  return { ...row };
}
// What Proxmox last said of this row holds: nothing has to be looked up.
export const trustedVm = row => !!row.host_id && row.pve_available === 1 && !row.pve_power_error && row.pve_power_status !== 'stopped';
// The machine is no longer where this row says. `places`: the VMs that carry
// its UUID in a complete read of its Proxmox (host-vm-lookup.mjs), or null.
// A VM that is still there is left alone: a restored copy has the same UUID.
export const leftPlace = (row, places) => row.pve_available === 0 || ['proxmox_vm_not_found', 'proxmox_machine_uuid_mismatch'].includes(row.pve_power_error) ||
  (places !== null && !places.some(vm => vm.vmid === row.pve_vmid));

// What approving this machine as the VM at `to` ({ conn, vmid }) does to the desktops
// there are. `left(row)`: this desktop's machine is no longer where its row says. Nothing is changed here; approval works it out twice, before it
// asks Proxmox and inside its transaction, and both must agree (`key`).
// - keep: the row that is this machine's desktop from now on, null for a new one
// - moves: `keep` was under another number
// - taken: other desktops of the same machine, which join it
// - drop: the row of another machine under that number, which goes
// - swap: another machine's registered desktop there takes the old number; only within one Proxmox, because
//   nothing says that this other machine changed its Proxmox as well
// `previous`: see vmDesktops. The administrator named it, so it is asked neither whether it left nor about its UUID.
export function vmPlan(store, uuid, to, left, previous = null) {
  const rows = vmDesktops(store, uuid, to, previous), at = rows.filter(row => row.pve_conn === to.conn && row.pve_vmid === to.vmid);
  if (at.length > 1) throw new HttpError(409, 'desktop_changed');
  const here = at[0] ?? null, same = here?.machine === uuid, free = !!here && (same || !here.machine);
  const gone = rows.filter(row => row !== here && row.machine === uuid && (row.id === previous || left(row))), pc = pcDesktop(store, uuid, previous);
  const keep = free && (here.host_id || !gone.length) ? here : gone[0] ?? null, moves = !!keep && keep !== here;
  const taken = [pc, ...gone, same ? here : null].filter(row => row && row !== keep);
  const swap = here && here !== keep && !free && here.host_id && moves && keep.pve_conn === to.conn ? here : null, drop = here && here !== keep && !same && !swap ? here : null;
  const key = JSON.stringify([keep, drop, swap, ...taken].map(row => row && [row.id, row.pve_conn, row.pve_vmid, row.pve_node, row.pve_machine_uuid, row.pve_available, row.host_id]));
  // joins: every desktop that changes its place or id here; the administrator has to have recognised the first one.
  return { here, keep, moves, taken, drop, swap, key, joins: [pc, ...(moves ? [keep] : []), ...taken.filter(row => row !== pc)].filter(Boolean) };
}

// --- changes, all inside the caller's transaction --------------------------------
// From now on this desktop is the machine with this UUID, because an administrator said so. Who may use it stays: every
// other way to another UUID takes the assignments away (store.mjs bindMachineIdentity, replacingHost).
export function nowThisMachine(store, id, uuid, actor, now) {
  inTransaction(store);
  store.db.prepare('UPDATE hosts SET machine_uuid=? WHERE desktop_id=?').run(uuid, id);
  store.db.prepare('UPDATE local_pc_approvals SET machine_uuid=? WHERE desktop_id=?').run(uuid, id);
  store.db.prepare("UPDATE desktops SET pve_machine_uuid=?,pve_machine_checked_at=? WHERE id=? AND kind='vm'").run(uuid, now, id);
  store.audit('desktop_machine_changed', actor, id, now);
}
// The connection that is meant when nobody named one: only ever the one and only.
export function onlyConnection(store) {
  const list = connectionList(store); if (list.length !== 1) throw new HttpError(400, 'proxmox_connection_required');
  return list[0].n;
}
export function addVmDesktop(store, { name, conn = onlyConnection(store), vmid, node, now }) {
  inTransaction(store);
  const id = freeVmDesktopId(store, vmid);
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at,pve_conn,pve_vmid,pve_available,pve_node,pve_power_status,pve_seen_at) VALUES(?,?,'vm',?,'Windows',1,?,?,?,1,?,'unknown',?)").run(id, name, vmDescription(vmid), now, conn, vmid, node, now);
  return id;
}
export function addPcDesktop(store, id, name, now) {
  inTransaction(store);
  store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc',?,'Windows',1,?)").run(id, name, localPcDescription, now);
  return id;
}
// The VM row goes to another place ({ conn, node, vmid }; the same Proxmox without `conn`); `swap` gets the one it leaves.
export function moveVmDesktop(store, row, to, swap, actor, now) {
  inTransaction(store);
  const put = (desktop, { conn = desktop.pve_conn, ...place }) => {
    // Only the texts this server wrote itself carry the VM ID.
    const name = desktop.name === `VM ${desktop.pve_vmid}` ? `VM ${place.vmid}` : desktop.name, description = desktop.description === vmDescription(desktop.pve_vmid) ? vmDescription(place.vmid) : desktop.description;
    store.db.prepare("UPDATE desktops SET pve_node=?,pve_vmid=?,name=?,description=? WHERE id=? AND kind='vm'").run(place.node, place.vmid, name, description, desktop.id);
    // What the other Proxmox said last (on or off, tags, pool, why it could not be read) says nothing about the VM here.
    if (conn !== desktop.pve_conn) store.db.prepare("UPDATE desktops SET pve_conn=?,pve_power_status='unknown',pve_power_checked_at=NULL,pve_power_error=NULL,pve_tags='[]',pve_pool=NULL WHERE id=?").run(conn, desktop.id);
    store.qemuAgentOption.delete(desktop.id); clearWaiting(store, desktop.id);
    store.audit('desktop_vm_relocated', actor, `${desktop.id}:${desktop.pve_node}:${desktop.pve_vmid}:${place.node}:${place.vmid}${conn === desktop.pve_conn ? '' : `:${desktop.pve_conn}:${conn}`}`, now);
  };
  put(row, to); if (swap) put(swap, { node: row.pve_node, vmid: row.pve_vmid });
}
// Another machine has the number now: the old desktop and its assignments go.
export function dropDesktop(store, id, actor, now) {
  inTransaction(store);
  store.db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE desktop_id=? AND status='approved'").run(id);
  store.dropDesktopAssignments(id, actor, now); clearWaiting(store, id); deleteRow(store, id);
  store.audit('desktop_deleted', actor, id, now);
}
// A Proxmox connection is removed (admin-proxmox.mjs): its rows without a Host go along. No list showed them, so the record
// of the connection is the only one; what an assignment to one of them said is recorded as always. Returns their ids.
export function dropHostlessVms(store, conn, actor, now) {
  inTransaction(store);
  const ids = store.db.prepare("SELECT id FROM desktops d WHERE d.kind='vm' AND d.pve_conn=? AND NOT EXISTS(SELECT 1 FROM hosts h WHERE h.desktop_id=d.id AND h.revoked=0) ORDER BY d.id").all(conn).map(row => row.id);
  for (const id of ids) {
    store.db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE desktop_id=? AND status='approved'").run(id);
    store.dropDesktopAssignments(id, actor, now); clearWaiting(store, id); deleteRow(store, id);
  }
  return ids;
}
// Desktop `fromId` goes on as `toId`; the row of `fromId` is deleted last, because its
// assignments, its Host and its requests hang on it. `take`: `toId` was made for this (or
// has no Host of its own), so it also gets the name and everything else an administrator
// set. Otherwise both were desktops, and `toId` keeps what it has: who is on both keeps the
// permissions of `toId`, with the favorite, group and last use of either. `host`: whose registered Host goes on when
// both have one; the machine has only one of the two tokens.
export function joinDesktop({ store, vault }, fromId, toId, { take = false, host = 'to', actor, now }) {
  inTransaction(store);
  const { db } = store, row = id => db.prepare('SELECT * FROM desktops WHERE id=?').get(id), from = row(fromId), to = row(toId);
  if (!from || !to || fromId === toId) throw Error('desktop_not_found');
  const own = from.description !== (from.kind === 'pc' ? localPcDescription : vmDescription(from.pve_vmid));
  if (take) db.prepare('UPDATE desktops SET name=?,description=?,enabled=?,created_at=?,former_id=? WHERE id=?').run(from.name, own ? from.description : to.kind === 'pc' ? localPcDescription : vmDescription(to.pve_vmid), from.enabled, from.created_at, fromId, toId);
  else db.prepare('UPDATE desktops SET former_id=COALESCE(former_id,?) WHERE id=?').run(fromId, toId);
  for (const old of db.prepare('SELECT * FROM assignments WHERE desktop_id=?').all(fromId)) {
    const has = db.prepare('SELECT via_admin FROM assignments WHERE user_id=? AND desktop_id=?').get(old.user_id, toId);
    if (!has) { db.prepare('UPDATE assignments SET desktop_id=? WHERE user_id=? AND desktop_id=?').run(toId, old.user_id, fromId); continue; }
    // An administrator's own marks are no assignment: a real one replaces them.
    if (has.via_admin === 1 && old.via_admin === 0) db.prepare('UPDATE assignments SET via_admin=0,clipboard_permissions=?,rdp_redirections=?,sound_card_add=? WHERE user_id=? AND desktop_id=?').run(old.clipboard_permissions, old.rdp_redirections, old.sound_card_add, old.user_id, toId);
    db.prepare('UPDATE assignments SET favorite=max(favorite,?),last_used_at=NULLIF(max(COALESCE(last_used_at,0),?),0),group_id=COALESCE(group_id,?) WHERE user_id=? AND desktop_id=?').run(old.favorite, old.last_used_at ?? 0, old.group_id, old.user_id, toId);
  }
  db.prepare('UPDATE usage_connections SET desktop_id=? WHERE desktop_id=?').run(toId, fromId);
  // The registered Host comes along with its token, unless the other desktop has one.
  if (host === 'from' && db.prepare('SELECT 1 FROM hosts WHERE desktop_id=? AND revoked=0').get(fromId)) {
    db.prepare("UPDATE host_requests SET status='rejected',credentials_sealed=NULL WHERE desktop_id=? AND status='approved'").run(toId);
    db.prepare('DELETE FROM hosts WHERE desktop_id=?').run(toId);
  }
  db.prepare('DELETE FROM hosts WHERE desktop_id=? AND revoked=1').run(toId);
  const moved = !db.prepare('SELECT 1 FROM hosts WHERE desktop_id=?').get(toId) && db.prepare('UPDATE hosts SET desktop_id=? WHERE desktop_id=?').run(toId, fromId).changes === 1;
  if (moved && to.kind === 'pc') db.prepare("INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) SELECT desktop_id,id,lower(machine_uuid),?,? FROM hosts WHERE desktop_id=? AND revoked=0").run(now, actor, toId);
  // An approved Host that has not fetched its registration yet gets it with the new id; closing the request instead
  // would leave it without one for good. Without its Host, or unreadable, the Host has to ask again.
  for (const request of db.prepare("SELECT id,credentials_sealed FROM host_requests WHERE desktop_id=? AND status='approved'").all(fromId)) {
    let sealed = null;
    if (moved) try { const value = vault.open(request.credentials_sealed); if (value?.kind === 'host-request-v1') sealed = vault.seal({ ...value, credentials: { ...value.credentials, desktopId: toId } }); } catch { /* See above. */ }
    db.prepare('UPDATE host_requests SET status=?,credentials_sealed=? WHERE id=?').run(sealed ? 'approved' : 'rejected', sealed, request.id);
  }
  db.prepare('UPDATE host_requests SET desktop_id=? WHERE desktop_id=?').run(toId, fromId);
  clearWaiting(store, fromId); clearWaiting(store, toId);
  deleteRow(store, fromId);
  store.audit(from.kind === to.kind ? 'desktops_joined' : 'desktop_kind_changed', actor, `${fromId}:${toId}`, now);
}

// --- around the transaction --------------------------------------------------------
// A desktop that is in use, has a power action under way or is being updated stays as it
// is. Without a relay only the database is asked. A power action whose answer never came
// stays marked as under way; nothing takes longer than this.
const powerMs = 15 * 60000;
export function assertDesktopIdle({ store, relay = null, vmAudio = null }, id, now = Date.now()) {
  if (store.db.prepare('SELECT 1 FROM power_tasks WHERE active=1 AND desktop_id=? AND submitted_at>?').get(id, now - powerMs) || relay?.pcPower?.busy(id)) throw new HttpError(409, 'power_in_progress');
  if (!relay) return;
  // One that waits for its turn, or ended without an answer, holds nothing.
  if (['dispatched', 'accepted', 'downloading', 'verifying', 'installing'].includes(relay.hostUpdate?.operations.get(id)?.status)) throw new HttpError(409, 'host_update_in_progress');
  const seen = desktopActivitySnapshot({ relay, vmAudio, store, now }, id);
  const counts = seen ? [...Object.values(seen.sessions), ...Object.values(seen.channels), ...['display', 'console', 'vmConfig', 'sessionCleanup'].map(key => seen.operations[key])] : [null];
  if (counts.some(value => value === null)) throw new HttpError(503, 'host_activity_unavailable');
  if (counts.some(value => value !== 0)) throw new HttpError(409, 'host_registration_busy');
}
// After the commit: what this process remembers of a desktop that is gone or stands elsewhere.
export function forgetDesktop({ relay, power, vmStates, pcPower }, id) {
  relay.previews?.forget(id);
  for (const map of [relay.hostUpdate?.operations, relay.hostUpdate?.outcomes, pcPower?.operations, pcPower?.awakeLate]) map?.delete(id);
  power?.dropLate(id); vmStates?.forget(id);
}
