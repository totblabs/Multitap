import { HttpError } from './errors.mjs';
import { keepAsLocalPc, linkVm, vmCandidates } from './vm-link.mjs';

export const vmCandidatesPath = '/api/v1/admin/desktops/vm-candidates';

// The administrator's routes about which machine is which desktop (vm-link.mjs):
//   GET  /api/v1/admin/desktops/vm-candidates[?id=<desktop>]
//   POST /api/v1/admin/desktops/<desktop>/link-vm
//   POST /api/v1/admin/desktops/<desktop>/to-local-pc
// m: what vm-link.mjs works with. Returns whether the request was one of these.
export async function machineRoutes(m, { req, path, body, send, currentAdmin }) {
  const change = /^\/api\/v1\/admin\/desktops\/([A-Za-z0-9_-]{1,80})\/(link-vm|to-local-pc)$/.exec(path), list = path === vmCandidatesPath;
  if (!change && !list) return false;
  if (!m) throw new HttpError(503, 'admin_unavailable');
  if (req.method !== (list ? 'GET' : 'POST')) throw new HttpError(405, 'method_not_allowed');
  const authorize = () => {
    const current = currentAdmin();
    if (!m.requests.store.onboarding(current).complete) throw new HttpError(428, 'proxmox_setup_required');
    return current.id;
  };
  if (list) {
    const query = [...new URL(req.url, 'http://localhost').searchParams];
    if (query.some(([key, value]) => key !== 'id' || !/^[A-Za-z0-9_-]{1,80}$/.test(value)) || query.length > 1) throw new HttpError(400, 'invalid_desktop_id');
    authorize(); const found = await vmCandidates(m, { id: query[0]?.[1] ?? null }); authorize();
    send(200, found); return true;
  }
  const input = await body(req, 1024);
  send(200, await (change[2] === 'link-vm' ? linkVm : keepAsLocalPc)(m, change[1], input, authorize)); return true;
}
