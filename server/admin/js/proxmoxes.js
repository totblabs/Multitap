// The Proxmox servers this Multitap server is connected to (GET /inventory `proxmoxConnections`). With one of them the
// console reads and looks as it always did; names, the list and the extra columns are there from the second one on.
import { messages } from './labels.js';
import { t } from './i18n.js';

// One row per Proxmox, in the order the server gives them. An older server sends `proxmox` alone: that connection has no
// number, and is asked through the addresses without one (pvePath).
export function proxmoxes(data) {
  const one = data?.proxmox, list = Array.isArray(data?.proxmoxConnections) ? data.proxmoxConnections : null;
  if (!list) return one?.configured ? [{ name: null, off: false, desktopCount: null, ...one, connection: null }] : [];
  if (list.length !== 1 || list[0].off || !one?.configured) return list;
  // The only one is `proxmox` as well, which every check renews first.
  const { connection, name, off, desktopCount } = list[0];
  return [{ ...list[0], ...one, connection, name, off, desktopCount }];
}
export const several = data => Array.isArray(data?.proxmoxConnections) && data.proxmoxConnections.length > 1;
export const proxmoxOf = (data, connection) => proxmoxes(data).find(row => row.connection === connection) ?? null;
// Where a Proxmox is asked and changed.
export const pvePath = (row, rest = '') => (Number.isSafeInteger(row?.connection) ? '/proxmox/connections/' + row.connection : '/proxmox') + rest;
// The setup script is the same for every Proxmox: its SHA-256 comes once, with `proxmox`.
export const scriptSha = data => data?.proxmox?.setupScriptSha256;

const hostOf = endpoint => { try { return new URL(endpoint).host; } catch { return ''; } };
// What a Proxmox is called: the name an administrator wrote, else its address, else its number. Never "서버" alone.
export const nameOf = row => row?.name || hostOf(row?.endpoint) || t('proxmoxes.unnamed', { connection: row?.connection ?? '?' });
export const connectionName = (data, connection) => nameOf(proxmoxOf(data, connection) ?? { connection });
// The Proxmox of a VM, only while there is more than one to tell apart; null otherwise and for a local PC.
export const serverOf = (data, desktop) => several(data) && desktop?.kind !== 'pc' && Number.isSafeInteger(desktop?.pve_conn) ? proxmoxOf(data, desktop.pve_conn) ?? { connection: desktop.pve_conn, name: null } : null;
// "본사 · pve1", or the node alone with one Proxmox.
export const nodeText = (data, desktop) => { const row = serverOf(data, desktop), node = desktop?.pve_node || ''; return [row ? nameOf(row) : null, node].filter(Boolean).join(' · '); };
// A place the server found a VM at ({ connection, connectionName, node, vmid, vmName }) in a few words.
export const placeText = (data, place) => `VM ${place.vmid}${place.vmName ? ' · ' + place.vmName : ''} (${[several(data) ? place.connectionName || connectionName(data, place.connection) : null, place.node].filter(Boolean).join(' · ')})`;
// Names in one line: five at most.
export const shortNames = names => names.length > 5 ? t('desktops.deleteNamesMore', { names: names.slice(0, 5).join(', '), more: names.length - 5 }) : names.join(', ');

// A Proxmox that is not used is never asked, so "not found" says nothing about it: which ones, in one line, or null.
// `except`: one that was not meant to be searched.
export const notSearched = (data, except = null) => { const off = proxmoxes(data).filter(row => row.off && row.connection !== except); return off.length ? t('proxmoxes.notSearched', { names: shortNames(off.map(nameOf)) }) : null; };

// Proxmox answers an expired token, a deleted one, a disabled account and a wrong secret with the same words, and its answer to
// a missing right reaches this page under the same code: only the date this server was given tells more. Past: true or false,
// null while no date is known.
export const tokenPast = row => { const at = Date.parse(row?.expiresAt ?? ''); return Number.isFinite(at) ? at <= Date.now() : row?.expirySource === 'proxmox' ? false : null; };
const refusedText = row => { const past = tokenPast(row); return t(past ? 'proxmoxes.tokenExpired' : past === null ? 'proxmoxes.tokenRefusedUndated' : 'proxmoxes.tokenRefused'); };
// What a failed answer of this Proxmox means, in words.
export const failureText = (row, code, text = messages[code]) => code === 'proxmox_permission_denied' ? refusedText(row) : text ?? t('common.37');
// Why a Proxmox is not well: { text, code }, or null. Its own check may have failed on the way (state.pveErrors), or the
// server says it does not answer.
export function proxmoxFailure(state, row) {
  if (!row || row.off) return null;
  const own = several(state?.data) ? state.pveErrors?.get(row.connection) : state?.pveError ? { text: state.pveError, code: state.pveErrorCode } : null;
  if (own) return { ...own, text: failureText(row, own.code, own.text) };
  return row.state === 'error' ? { text: failureText(row, row.errorCode), code: row.errorCode ?? null } : null;
}
// A VM that is not where it was registered: not there any more, or its number is another VM's. Null while it is, or nobody knows.
export const vmGone = desktop => desktop.pve_power_error === 'proxmox_vm_not_found' ? 'missing' : desktop.pve_power_error === 'proxmox_machine_uuid_mismatch' ? 'replaced' : null;
export const proxmoxChecking = (state, row) => several(state?.data) ? state.pveChecking?.has(row.connection) === true : state?.pveBusy === true;
// A Proxmox that nobody expects back: its settings cannot be read, or it has not answered for a day. "로컬 PC로 남기기" is
// offered for its desktops then, not over a restart.
const goneAfterMs = 86400000;
export function goneForGood(state, row, now = Date.now()) {
  if (!row) return false;
  if (row.off || row.errorCode === 'proxmox_settings_unreadable') return true;
  const answered = Date.parse(row.checkedAt ?? '');
  return !!proxmoxFailure(state, row) && Number.isFinite(answered) && now - answered >= goneAfterMs;
}

// What the checks found: local PCs that are VMs of one of these Proxmox servers (GET /desktops/vm-candidates, and `localPcs` of
// a check, which knows one Proxmox). One row per PC with every place it was found at. `ready`: there is one place, and
// every answer that named it said that it can be linked without a question.
export function vmCandidates(state) {
  const data = state?.data, used = new Set(proxmoxes(data).filter(row => !row.off).map(row => row.connection)), rows = new Map();
  for (const [connection, candidates] of state?.localPcs ?? []) {
    if (!used.has(connection)) continue;
    for (const candidate of candidates) {
      const desktop = data.desktops?.find(d => d.id === candidate.desktopId);
      if (desktop?.kind !== 'pc' || desktop.localPcApproved !== true) continue;
      const row = rows.get(candidate.desktopId) ?? { ...candidate, name: desktop.name, places: [], ready: true };
      for (const place of candidate.places ?? []) if (used.has(place.connection ?? connection) && !row.places.some(p => p.connection === place.connection && p.node === place.node && p.vmid === place.vmid)) row.places.push(place);
      row.ready &&= candidate.ready === true;
      rows.set(candidate.desktopId, row);
    }
  }
  // The places in the order of the Proxmox list, whoever answered first. A PC that is on while the only VM like it is off is
  // a PC with a copy: nothing to offer.
  const order = [...used]; for (const row of rows.values()) row.places.sort((a, b) => order.indexOf(a.connection) - order.indexOf(b.connection));
  return [...rows.values()].filter(row => row.places.some(place => !place.copy)).map(row => ({ ...row, ready: row.ready && row.places.length === 1 })).sort((a, b) => a.name.localeCompare(b.name, 'ko', { numeric: true }));
}
