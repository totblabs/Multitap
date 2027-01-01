import { createHash } from 'node:crypto';
import { HttpError } from './errors.mjs';
import { accessOf, readRights } from './proxmox-access.mjs';

// Another address for the Proxmox of the registered desktops (docs/design-multi-proxmox.md chapter 11, item 5, and P17): is it
// the same one? Every registered VM is looked for there by its SMBIOS UUID before anything is saved. Read-only.
//
// places: where each VM was found ({ desktopId, node, vmid, moved }). missing: the others, and why:
//   gone      no VM there carries the UUID
//   other     another VM has the desktop's VM ID there
//   off       the VM there is off while its Host is connected to this server: a copy (a restored VM keeps the UUID),
//             and the one the Host runs on is somewhere else
//   several   several VMs carry it and nothing says which
//   taken     it was found, under a VM ID another registered desktop keeps
//   unread    Proxmox did not show enough of its VMs to say
export async function findRegistered({ proxmox, config, targets, connected = () => false, signal }) {
  // First what the token may do: this one answer also tells an address that does not answer, another certificate (nothing is
  // sent then) and a refused token from a Proxmox without the desktops.
  const rights = await readRights(proxmox, config, { signal });
  const sees = accessOf(rights).audit;
  if (sees === null) throw rights.error;
  if (sees === 'none') throw new HttpError(502, 'proxmox_audit_missing');
  const read = list => proxmox.inventory(config, { targets: list.map(({ node, vmid, expectedUuid }) => ({ node, vmid, expectedUuid })), enrich: false, signal });
  const here = vm => vm?.powerError === undefined && vm?.machineUuid !== undefined;
  const on = new Map(targets.map(target => [target.desktopId, connected(target.desktopId)]));
  const found = new Map(), why = new Map();
  const exact = await read(targets);
  targets.forEach((target, index) => {
    if (here(exact[index]) && (!on.get(target.desktopId) || exact[index].status === 'running')) found.set(target.desktopId, { node: target.node, vmid: target.vmid });
  });
  const rest = targets.filter(target => !found.has(target.desktopId));
  if (rest.length) {
    // Not at the recorded place: on another node, under another VM ID, or not there.
    let index = null;
    try { index = await proxmox.machineIndex(config, { signal }); } catch { /* unread below */ }
    const complete = index !== null && !index.unread && !index.scoped;
    const carriers = new Map(rest.map(target => [target.desktopId, index?.machines.get(target.expectedUuid) ?? []]));
    const asked = rest.filter(target => on.get(target.desktopId)).flatMap(target => carriers.get(target.desktopId).map(({ node, vmid }) => ({ node, vmid, expectedUuid: target.expectedUuid })));
    // Each VM once: two desktops can carry one UUID.
    const once = [...new Map(asked.map(vm => [vm.vmid, vm])).values()];
    const live = new Map((once.length ? await read(once) : []).map(vm => [vm.vmid, vm]));
    for (const target of rest) {
      const id = target.desktopId, list = carriers.get(id);
      if (!list.length) {
        const there = exact[targets.indexOf(target)];
        why.set(id, here(there) ? 'off' : !complete ? 'unread' : 'gone');
        continue;
      }
      let choice = list;
      if (on.get(id)) {
        choice = list.filter(vm => live.get(vm.vmid)?.status === 'running');
        if (!choice.length) { why.set(id, list.some(vm => !here(live.get(vm.vmid))) ? 'unread' : 'off'); continue; }
      } else if (list.length > 1) {
        choice = list.filter(vm => vm.vmid === target.vmid);
        if (!choice.length) choice = list;
      }
      // One carrier among the VMs that were read is the VM only when all of them were.
      if (choice.length > 1) why.set(id, 'several');
      else if (!complete && !on.get(id)) why.set(id, 'unread');
      else found.set(id, { node: choice[0].node, vmid: choice[0].vmid });
    }
  }
  // One VM is one desktop: the one that is recorded there, or none of those that carry its UUID.
  const claims = Map.groupBy(found.entries(), ([, place]) => place.vmid);
  for (const target of targets) {
    const place = found.get(target.desktopId);
    if (place && place.vmid !== target.vmid && claims.get(place.vmid).length > 1) { found.delete(target.desktopId); why.set(target.desktopId, 'taken'); }
  }
  // VM IDs are unique here: a desktop that stays unfound keeps its number, and nobody can move onto it.
  const held = new Set(targets.filter(target => !found.has(target.desktopId)).map(target => target.vmid));
  for (let again = true; again;) {
    again = false;
    for (const target of targets) {
      const place = found.get(target.desktopId);
      if (!place || place.vmid === target.vmid || !held.has(place.vmid)) continue;
      found.delete(target.desktopId); why.set(target.desktopId, 'taken'); held.add(target.vmid); again = true;
    }
  }
  // Whatever else is known: under the number the desktop keeps there is another machine.
  targets.forEach((target, index) => { if (!found.has(target.desktopId) && why.get(target.desktopId) !== 'off' && exact[index]?.powerError === 'proxmox_machine_uuid_mismatch') why.set(target.desktopId, 'other'); });
  const places = targets.filter(target => found.has(target.desktopId)).map(target => {
    const place = found.get(target.desktopId);
    return { desktopId: target.desktopId, ...place, moved: place.node !== target.node || place.vmid !== target.vmid };
  });
  return { places, missing: targets.filter(target => !found.has(target.desktopId)).map(target => ({ desktopId: target.desktopId, reason: why.get(target.desktopId) })),
    access: accessOf(rights, places.map(place => place.vmid), { seen: places.length > 0 }) };
}

// Saved without these, the desktop would stand on another machine: with `other` nobody could connect to it any more, with
// `off` switching it on would start the copy. Nothing is saved until the administrator took care of it.
export const wrongMachine = new Set(['other', 'off']);
// What the administrator agrees to: this address, without exactly these desktops for exactly these reasons.
export const missingConfirmation = (endpoint, missing) => createHash('sha256').update(JSON.stringify([endpoint, missing.map(({ desktopId, reason }) => [desktopId, reason])])).digest('hex').slice(0, 32);

// A Proxmox that is added: is it one that is there already, under another name, port or node (P5, P6)? The same VMs say so:
// node, VM ID and UUID are all equal in both. A VM restored to another Proxmox can have all three as well, so the
// administrator is asked and nothing is refused. That both certificates come from one authority is only told beside it: a node
// that was taken out of a cluster keeps it.
// index: what the new one shows (proxmox.machineIndex). others: [{ n, name, ca, targets, index }], targets being the
// registered VMs of that connection and index what it shows itself, null where it did not answer in time.
// Returns the connections with such VMs, the most of them first: of counts the VMs known there.
const placesIn = index => index ? [...index.machines].flatMap(([uuid, list]) => list.map(vm => `${vm.node}:${vm.vmid}:${uuid}`)) : [];
export function sameProxmox(index, ca, others) {
  const shown = new Set(placesIn(index));
  return others.map(other => {
    const known = new Set([...other.targets.map(target => `${target.node}:${target.vmid}:${target.expectedUuid}`), ...placesIn(other.index)]);
    return { connection: other.n, name: other.name, same: [...known].filter(place => shown.has(place)).length, of: known.size, sameCa: !!ca && ca === other.ca };
  }).filter(({ same }) => same).sort((a, b) => b.same - a.same || a.connection - b.connection);
}
// What the administrator agrees to: this address, although it looks like exactly these connections.
export const sameConfirmation = (endpoint, found) => createHash('sha256').update(JSON.stringify([endpoint, found.map(({ connection }) => connection).sort((a, b) => a - b)])).digest('hex').slice(0, 32);
