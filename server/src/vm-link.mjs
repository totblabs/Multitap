import { randomUUID } from 'node:crypto';
import { HttpError, fields } from './errors.mjs';
import { addPcDesktop, addVmDesktop, dropDesktop, joinDesktop, moveVmDesktop, pcDesktop, vmDesktops } from './desktop-kind.mjs';
import { connectionOf, connectionStands, openConnection } from './proxmox-connections.mjs';
import { tellingUuid } from './proxmox.mjs';

// Which VM is this desktop (docs/design-multi-proxmox.md chapters 5 and 6). A machine that was registered as a local PC turns
// out to be a VM of a Proxmox that was added later; a VM was moved to another Proxmox; a VM whose Proxmox is gone goes on as
// a local PC. The SMBIOS UUID says which machine a VM is, and an administrator says yes: the UUID is the Host's own word, and
// whoever is assigned to the desktop gets the power of that VM with it.
//
// A VM that is off is never taken for the machine while its Host is connected: it is a restored copy with the same UUID, and
// "turn on" would start the copy. While both are off nobody can tell, so the administrator confirms that one by itself.
//
// m: { requests (HostRequests: store, vault, proxmox, now, lookup, who is connected, who is busy), relay, relocation, readMs }.
// relay and relocation may be missing: then only the database is looked at.
const desktopSql = `SELECT d.*,h.id AS host_id,h.hostname AS host_name,h.last_seen_at AS host_seen_at,lower(CASE d.kind WHEN 'pc' THEN p.machine_uuid ELSE COALESCE(d.pve_machine_uuid,h.machine_uuid) END) AS machine
  FROM desktops d JOIN hosts h ON h.desktop_id=d.id AND h.revoked=0 LEFT JOIN local_pc_approvals p ON p.desktop_id=d.id AND p.host_id=h.id
  WHERE ((d.kind='pc' AND p.desktop_id IS NOT NULL) OR (d.kind='vm' AND d.pve_vmid IS NOT NULL))`;
const registeredDesktop = (store, id) => store.db.prepare(desktopSql + ' AND d.id=?').get(id) ?? null;
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const at = (row, place) => row.pve_conn === place.conn && row.pve_vmid === place.vmid;
// Answers a page within the time it waits. What was asked goes on and ends by itself.
async function within(ms, promise) {
  let timer; const late = new Promise((_, reject) => { timer = setTimeout(() => reject(new HttpError(502, 'proxmox_unreachable')), Math.max(0, ms)); });
  try { return await Promise.race([promise, late]); } finally { clearTimeout(timer); }
}
// Four at a time, in order.
async function each(list, work) {
  let next = 0; await Promise.all(Array.from({ length: Math.min(4, list.length) }, async () => { while (next < list.length) await work(list[next++]); }));
}

// The VMs that carry the UUID of a desktop, in every Proxmox that is used. Without `id`: of every local PC, and only those
// that were found somewhere; a PC that is no VM is not in the list. connection: only desktops found in that one (after it was
// added or checked): then no other Proxmox is waited for. Reads one snapshot of each Proxmox at most (host-vm-lookup.mjs), then
// the places that were found. With `id` it is read anew unless that was done seconds ago: an administrator who has just moved
// the VM is not told where it was. until: when the answer has to be there (performance.now).
export async function vmCandidates(m, { id = null, connection = null, until = performance.now() + (m.readMs ?? 15000) - 1000 } = {}) {
  const { requests } = m, { store, lookup } = requests;
  const rows = id === null ? store.db.prepare(desktopSql + " AND d.kind='pc' ORDER BY d.name,d.id").all() : [registeredDesktop(store, id)];
  if (!rows[0] && id !== null) throw new HttpError(404, 'desktop_not_found');
  // Boards that share one UUID would be shown as each other's VM.
  const desktops = rows.map(row => ({ ...row, telling: tellingUuid(row.machine), online: requests.hostOnline(row.id) })), now = requests.now();
  const wanted = desktops.filter(row => row.telling).map(row => ({ uuid: row.machine, createdAt: id === null ? 0 : now, since: row.online ? now : null }));
  const running = wanted.length ? lookup.refresh(wanted, { of: connection, fresh: id !== null }) : null;
  if (running) await within(until - performance.now(), running).catch(() => {});
  const used = lookup.used(), whole = new Map(used.map(value => [value.n, !!value.snapshot && !value.errorCode]));
  const candidates = desktops.map(row => ({ row, places: row.telling ? lookup.carriers(row.machine) : [] })).filter(({ places }) => (id !== null || places.length) && (connection === null || places.some(place => place.connection === connection)));
  await each(candidates.flatMap(({ row, places }) => places.map(place => ({ row, place }))), async ({ row, place }) => {
    place.consoleReady = null;
    try {
      const { value } = openConnection(requests, place.connection), left = () => Math.min(until - performance.now(), connection === null || connection === place.connection ? Infinity : 2000);
      const { status } = await within(left(), requests.proxmox.vmStatus(value, place.node, place.vmid)); place.status = ['running', 'stopped'].includes(status) ? status : 'unknown';
      // Off, its display cannot be read: whether the Console can be used is not known.
      if (place.status === 'running' && typeof requests.proxmox.consoleSnapshot === 'function') place.consoleReady = await within(left(), requests.proxmox.consoleSnapshot(value, place.vmid, { node: place.node, expectedUuid: row.machine })).then(() => true, error => ['console_permission_denied', 'console_no_display'].includes(error.code) ? false : null);
    } catch { place.status = 'unknown'; }
  });
  const shown = candidates.map(({ row, places }) => {
    const online = requests.hostOnline(row.id);
    const list = places.map(({ connection: conn, vmid, ...place }) => {
      const holder = vmDesktops(store, row.machine, { conn, vmid }).find(other => other.id !== row.id && other.host_id && at(other, { conn, vmid }));
      return { connection: conn, connectionName: connectionOf(store, conn)?.name ?? null, vmid, ...place, copy: online && place.status === 'stopped', takenBy: holder ? { id: holder.id, name: holder.name } : null, ...(row.kind === 'vm' && at(row, { conn, vmid }) && row.pve_node === place.node ? { current: true } : {}) };
    });
    const free = list.filter(place => !place.copy);
    return { desktopId: row.id, name: row.name, kind: row.kind, online, places: list, ready: online && free.length === 1 && !free[0].takenBy && !free[0].current && free[0].status === 'running' && whole.get(free[0].connection) === true };
  });
  const read = used.filter(({ snapshot }) => snapshot).map(({ snapshot }) => snapshot.startedAt);
  return { candidates: shown, unread: used.filter(({ n }) => !whole.get(n)).map(({ n, name, errorCode }) => ({ connection: n, name, errorCode: errorCode ?? 'proxmox_lookup_incomplete' })), checkedAt: read.length ? new Date(Math.min(...read)).toISOString() : null };
}

// --- who is there ------------------------------------------------------------------
const sessionsOf = (relay, ids) => [...relay?.sessions?.values() ?? []].filter(session => ids.includes(session.desktopId));
const consolesOf = (relay, ids) => [...relay?.console?.grants?.values() ?? []].filter(grant => ids.includes(grant.desktopId) && !grant.closed);
// Refuses a power action or an update under way. Returns whether anything else holds one of these desktops.
function held(requests, ids) {
  let any = false;
  for (const id of ids) try { requests.assertIdle(id); } catch (error) { if (error.code !== 'host_registration_busy') throw error; any = true; }
  return any;
}
// Somebody is connected: their name, so that the administrator can tell them or end it knowingly.
function assertNobody(m, ids) {
  if (!held(m.requests, ids)) return;
  const userId = [...sessionsOf(m.relay, ids), ...consolesOf(m.relay, ids)][0]?.userId;
  if (userId === undefined) throw new HttpError(409, 'host_registration_busy');
  const user = m.requests.store.db.prepare('SELECT username,display_name FROM users WHERE id=?').get(userId);
  throw new HttpError(409, 'desktop_in_use', 'desktop_in_use', { account: user ? user.display_name || user.username : null });
}
// Ends what runs there, and waits until the Host has put its displays back: its channel is closed next.
async function endSessions(m, ids, actor, waitMs) {
  const sessions = sessionsOf(m.relay, ids);
  for (const session of sessions) {
    // The word every released app has for it: "the registration of this desktop changed".
    if (session.ws || m.relay.resume?.held(session)) m.relay.stop(session, 'desktop_changed'); else m.relay.sessions.delete(session.id);
  }
  for (const grant of consolesOf(m.relay, ids)) m.relay.console.retire(grant, 'console_cancelled');
  if (sessions.length) m.requests.store.audit('desktop_sessions_ended', actor, ids.join(':'));
  for (const until = performance.now() + waitMs; held(m.requests, ids) && performance.now() < until;) await sleep(50);
}

// --- a desktop is this VM from now on ---------------------------------------------------
const nodeName = value => typeof value === 'string' && /^[A-Za-z0-9_.-]{1,128}$/.test(value) && value !== '.' && value !== '..';
const flag = value => value === undefined || typeof value === 'boolean';
// What linking desktop `id` to `place` means for the rows there are. Worked out before Proxmox is asked and again inside the
// transaction; both must agree (`key`).
// - done: it is already so (two administrators pressed the same)
// - here: the row that has the place now. Without a Host it is the same VM from an old inventory (`take`: it is filled) or
//   one that was there before (`drop`). With one it is another desktop: `join`, when the administrator named it, or `swap`,
//   when the two VMs changed their numbers.
function work(store, id, place, joinInto) {
  const desktop = registeredDesktop(store, id);
  if (!desktop) {
    const after = store.db.prepare("SELECT id,pve_conn,pve_node,pve_vmid FROM desktops WHERE former_id=? AND kind='vm'").get(id);
    if (after && at(after, place) && after.pve_node === place.node) return { done: { desktopId: after.id, formerId: id } };
    throw after ? new HttpError(409, 'desktop_changed') : new HttpError(404, 'desktop_not_found');
  }
  if (desktop.kind === 'vm' && at(desktop, place) && desktop.pve_node === place.node && desktop.pve_available === 1 && !desktop.pve_power_error) return { done: { desktopId: id, formerId: null } };
  const rows = vmDesktops(store, desktop.machine, place).filter(row => row.id !== id && at(row, place));
  if (rows.length > 1) throw new HttpError(409, 'desktop_changed');
  const here = rows[0] ?? null, same = here?.machine === desktop.machine, taken = !!here?.host_id;
  const result = { desktop, here, join: taken && same && joinInto === here.id, swap: taken && !same && desktop.kind === 'vm' && desktop.pve_conn === place.conn && !!here.machine,
    take: !!here && !taken && desktop.kind === 'pc' && (same || !here.machine), ids: [id, ...(taken ? [here.id] : [])] };
  if (taken && !result.join && !result.swap) throw new HttpError(409, 'vm_already_registered', 'vm_already_registered', { id: here.id, name: here.name, same });
  if (joinInto !== undefined && !result.join) throw new HttpError(409, 'desktop_changed');
  return { ...result, drop: !!here && !taken && !result.take, key: JSON.stringify([desktop, here].map(row => row && [row.id, row.kind, row.pve_conn, row.pve_node, row.pve_vmid, row.pve_available, row.machine, row.host_id])) };
}
// The VM at this place, read from Proxmox right now.
async function readVm(proxmox, config, place, uuid, until) {
  const ask = promise => within(until - performance.now(), promise);
  let identity;
  try { identity = await ask(proxmox.machineIdentity(config, place.vmid, { node: place.node, expectedUuid: uuid })); }
  // Proxmox answers a VM that is not on the node with an error like any other (vm-relocate.mjs).
  catch (error) { throw ['proxmox_vm_not_found', 'proxmox_request_failed'].includes(error.code) ? new HttpError(404, 'vm_not_found') : ['proxmox_machine_uuid_mismatch', 'proxmox_machine_uuid_missing'].includes(error.code) ? new HttpError(409, 'vm_uuid_mismatch') : error; }
  const { status } = await ask(proxmox.vmStatus(config, place.node, place.vmid));
  if (!['running', 'stopped'].includes(status)) throw new HttpError(502, 'proxmox_invalid_response');
  return { ...identity, status };
}
// A locked Host from before lock-stream-v1 is unlocked through the Console only, once it is a VM.
const needsConsole = host => host?.lockStream !== true && (host?.capabilities?.consoleRecoveryReason === 'windows_session_locked' || host?.capabilities?.windowsLocked === true);

export async function linkVm(m, id, input, authorize) {
  const { requests } = m, { store, vault, proxmox } = requests;
  fields(input, ['connection', 'node', 'vmid', 'confirmOff', 'endSessions', 'joinInto']);
  if (!Number.isSafeInteger(input.connection) || input.connection < 1 || !nodeName(input.node) || !Number.isSafeInteger(input.vmid) || input.vmid < 100 || input.vmid > 999999999 ||
      !flag(input.confirmOff) || !flag(input.endSessions) || (input.joinInto !== undefined && typeof input.joinInto !== 'string')) throw new HttpError(400, 'invalid_vm_link');
  let actor = authorize(); requests.commissioned();
  const place = { conn: input.connection, node: input.node, vmid: input.vmid }, before = work(store, id, place, input.joinInto);
  if (before.done) return before.done;
  const { desktop, here, ids } = before, uuid = desktop.machine;
  if (!tellingUuid(uuid)) throw new HttpError(409, 'local_pc_uuid_shared');
  // Two Hosts with one UUID are connected at the same moment: two machines. Joining would cut one of them off.
  const twins = () => before.join && requests.hostOnline(id) && requests.hostOnline(here.id);
  if (twins()) throw new HttpError(409, 'local_pc_uuid_shared');
  if (input.endSessions !== true) assertNobody(m, ids); else held(requests, ids);
  const { revision, value: config } = openConnection(requests, place.conn), readMs = m.readMs ?? 15000, until = performance.now() + readMs * 0.6;
  const vm = await readVm(proxmox, config, place, uuid, until);
  const assertOn = () => {
    if (vm.status === 'running') return;
    if (requests.hostOnline(id)) throw new HttpError(409, 'vm_is_copy');
    if (input.confirmOff !== true) throw new HttpError(409, 'vm_off_confirmation_required');
  };
  assertOn();
  // The other desktop takes the number this one leaves, but only when its VM is there and runs: nobody was asked about it.
  let swapped = null;
  if (before.swap) {
    const old = { conn: place.conn, node: desktop.pve_node, vmid: desktop.pve_vmid };
    swapped = await readVm(proxmox, config, old, here.machine, until).catch(() => null);
    if (swapped?.status !== 'running') throw new HttpError(409, 'vm_already_registered', 'vm_already_registered', { id: here.id, name: here.name, same: false });
  }
  if (desktop.kind === 'pc' && needsConsole(m.relay?.hosts.get(id)) && !await within(until - performance.now(), proxmox.consoleSnapshot(config, place.vmid, { node: place.node, expectedUuid: uuid })).then(() => true, () => false)) throw new HttpError(409, 'unlock_first');
  actor = authorize();
  if (input.endSessions === true) await endSessions(m, ids, actor, m.endMs ?? 7000);
  const gone = [], result = store.transaction(() => {
    actor = authorize(); requests.commissioned(); const now = requests.now(), context = { store, vault };
    if (!connectionStands(store, place.conn, revision)) throw new HttpError(409, 'proxmox_settings_changed');
    const plan = work(store, id, place, input.joinInto);
    if (plan.done) return plan.done;
    if (plan.key !== before.key) throw new HttpError(409, 'desktop_changed');
    assertOn(); if (twins()) throw new HttpError(409, 'local_pc_uuid_shared');
    assertNobody(m, ids);
    gone.push(...ids);
    let targetId = id;
    if (plan.drop) { dropDesktop(store, here.id, actor, now); gone.push(here.id); }
    if (plan.join) targetId = here.id;
    else if (desktop.kind === 'vm') {
      if (!at(desktop, place) || desktop.pve_node !== place.node) moveVmDesktop(store, desktop, place, plan.swap ? here : null, actor, now);
      if (plan.swap) stands(store, here.id, { conn: place.conn, node: desktop.pve_node, vmid: desktop.pve_vmid }, here.machine, swapped, now);
    } else targetId = plan.take ? here.id : addVmDesktop(store, { name: desktop.name, ...place, now });
    stands(store, targetId, place, uuid, vm, now);
    // Of two registrations of one machine the one its Host uses stays: the connected one, else the one heard last.
    if (targetId !== id) joinDesktop(context, id, targetId, { take: !plan.join, host: !plan.join || requests.hostOnline(id) || (!requests.hostOnline(here.id) && (desktop.host_seen_at ?? 0) > (here.host_seen_at ?? 0)) ? 'from' : 'to', actor, now });
    return { desktopId: targetId, formerId: targetId === id ? null : id };
  });
  // The Host comes in again by itself, now as the other desktop.
  for (const other of gone) m.relocation?.forgetDesktop(other);
  m.relay?.vmTwins?.moved(result.desktopId);
  requests.changed(gone); return result;
}
// This row is that VM and Proxmox has just answered for it: every column a VM desktop has, or following, Console and a forced
// stop would not work until the next reading.
function stands(store, id, { conn, node, vmid }, uuid, vm, now) {
  store.db.prepare(`UPDATE desktops SET pve_conn=?,pve_node=?,pve_vmid=?,pve_available=1,pve_machine_uuid=?,pve_machine_checked_at=?,pve_power_status=?,pve_power_checked_at=?,pve_power_error=NULL,pve_seen_at=?,
    pve_os_type=?,pve_os_family=?,pve_os_source=? WHERE id=? AND kind='vm'`).run(conn, node, vmid, uuid, now, vm.status, now, now, vm.pveOsType ?? null, vm.osFamily ?? 'unknown', vm.osSource ?? 'unknown', id);
}

// --- and back (6.4) ----------------------------------------------------------------------
// A VM desktop goes on as a local PC: its Proxmox was given up, or the machine is a real PC now. No Proxmox is asked, so a
// dead one does not matter.
export async function keepAsLocalPc(m, id, input, authorize) {
  const { requests } = m, { store, vault } = requests;
  fields(input, ['confirm', 'endSessions']);
  if (!flag(input.endSessions)) throw new HttpError(400, 'invalid_vm_link');
  if (input.confirm !== true) throw new HttpError(400, 'local_pc_confirmation_required');
  let actor = authorize(); requests.commissioned();
  const plan = () => {
    const desktop = registeredDesktop(store, id);
    if (!desktop) {
      const after = store.db.prepare("SELECT id FROM desktops WHERE former_id=? AND kind='pc'").get(id);
      if (after) return { done: { desktopId: after.id, formerId: id } };
      throw new HttpError(404, 'desktop_not_found');
    }
    const other = desktop.kind === 'pc' ? desktop : pcDesktop(store, desktop.machine);
    if (other) throw new HttpError(409, 'local_pc_already_registered', 'local_pc_already_registered', { id: other.id, name: other.name });
    return { desktop, key: JSON.stringify([desktop.pve_conn, desktop.pve_node, desktop.pve_vmid, desktop.machine, desktop.host_id]) };
  };
  const before = plan(); if (before.done) return before.done;
  if (input.endSessions === true) { held(requests, [id]); await endSessions(m, [id], actor, m.endMs ?? 7000); } else assertNobody(m, [id]);
  const result = store.transaction(() => {
    actor = authorize(); requests.commissioned(); const now = requests.now(), after = plan();
    if (after.done) return after.done;
    if (after.key !== before.key) throw new HttpError(409, 'desktop_changed');
    assertNobody(m, [id]);
    const targetId = addPcDesktop(store, 'pc-' + randomUUID(), after.desktop.name, now);
    joinDesktop({ store, vault }, id, targetId, { take: true, actor, now });
    return { desktopId: targetId, formerId: id };
  });
  m.relocation?.forgetDesktop(id);
  requests.changed([id]); return result;
}
