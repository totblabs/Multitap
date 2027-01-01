import { HttpError } from './errors.mjs';

// What the token may do on the VMs, in Proxmox's own words (/access/permissions of the token itself), and why a connection
// through which no registered VM could be read is not well (docs/design-multi-proxmox.md chapter 11, items 4 and 6).
//
// The setup script gives its role on /vms with propagation (setup/proxmox.py). A token made by hand may have its rights on a
// pool or on single VMs only: it sees nothing at /vms and works for those VMs all the same. Proxmox's whole answer (without a
// path) names every such VM as /vms/<id>, its pools already worked in.

const own = (permissions, path) => { const value = permissions?.[path]; return value && typeof value === 'object' && !Array.isArray(value) ? value : null; };
const plain = value => !!value && typeof value === 'object' && !Array.isArray(value);
// The value is the propagation: a right at /vms that does not propagate reaches no VM. On the VM itself its presence is enough.
export const reachesAll = (permissions, privilege) => Number(own(permissions, '/vms')?.[privilege]) === 1;
const onVm = (map, vmid, privilege) => { const rights = own(map, '/vms/' + vmid); return rights ? Object.hasOwn(rights, privilege) : reachesAll(map, privilege); };

// permissions: the answer for /vms. map: the whole answer, asked only when /vms does not settle it; null when it was not
// needed or not given (then `error` says why).
export async function readRights(proxmox, config, { signal } = {}) {
  const permissions = await proxmox.call(config, '/access/permissions?path=%2Fvms', 'GET', '', { signal });
  if (!plain(permissions)) throw new HttpError(502, 'proxmox_invalid_response');
  const rights = { permissions, map: null, error: null };
  if (reachesAll(permissions, 'VM.Audit') && reachesAll(permissions, 'VM.PowerMgmt')) return rights;
  try {
    const map = await proxmox.call(config, '/access/permissions', 'GET', '', { signal });
    if (!plain(map)) throw new HttpError(502, 'proxmox_invalid_response');
    rights.map = map;
  } catch (error) { rights.error = error; }
  return rights;
}

// vmids: the registered VMs. seen: one of them was read just now, which needs the right to see it.
// audit: 'all' (every VM), 'some', 'none', or null when Proxmox did not say. power: whether the token may switch the
// registered VMs it sees (without one, every VM it sees), or null.
export function accessOf(rights, vmids = [], { seen = false } = {}) {
  if (!rights) return { audit: null, power: null };
  const { permissions, map } = rights, all = reachesAll(permissions, 'VM.Audit');
  const visible = Object.keys(map ?? {}).map(path => /^\/vms\/(\d+)$/.exec(path)?.[1]).filter(Boolean).map(Number).filter(vmid => onVm(map, vmid, 'VM.Audit'));
  const audit = all ? 'all' : seen || visible.length ? 'some' : map ? 'none' : null;
  if (all && reachesAll(permissions, 'VM.PowerMgmt')) return { audit, power: true };
  if (!map) return { audit, power: null };
  const registered = vmids.filter(vmid => onVm(map, vmid, 'VM.Audit')), asked = registered.length ? registered : visible;
  return { audit, power: asked.length ? asked.every(vmid => onVm(map, vmid, 'VM.PowerMgmt')) : all ? false : null };
}

// What Proxmox itself says about one VM. An HTTP error is its answer for a VM that is not there, and also what a proxy in
// front of a stopped Proxmox gives for everything: it counts only when Proxmox answered the question about the rights.
const aboutOneVm = new Set(['proxmox_machine_uuid_mismatch', 'proxmox_machine_uuid_missing']);
const needsAnswer = new Set(['proxmox_vm_not_found', 'proxmox_request_failed']);
const causes = ['proxmox_certificate_error', 'proxmox_permission_denied', 'proxmox_unreachable', 'proxmox_invalid_response'];

// Why not one of the registered VMs could be read, or null while Proxmox answered about at least one of them.
// answered: Proxmox said in the same check what the token may do.
export function connectionFailure(observations, { answered = false, access = null } = {}) {
  const codes = observations.map(row => row.powerError);
  if (!codes.length || codes.some(code => code === undefined || aboutOneVm.has(code) || (answered && needsAnswer.has(code)))) return null;
  const code = causes.find(cause => codes.includes(cause)) ?? 'proxmox_request_failed';
  // Proxmox answers and its VMs do not: the node they are on, not the address.
  if (code === 'proxmox_unreachable' && answered) return 'proxmox_vms_unread';
  return code === 'proxmox_permission_denied' && answered && access?.audit !== 'all' ? 'proxmox_audit_missing' : code;
}
