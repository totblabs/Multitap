// The console with one, several or no Proxmox connections before a stand-in of the server (admin-several-proxmox-ui*.test.mjs).
import assert from 'node:assert/strict';
import { iso, loadAdmin, workspaceFixture } from './admin-ui-harness.mjs';

export const D = 86400000, checked = iso(-3600000), script = 'ef'.repeat(32), answer = (status, value) => ({ ok: status < 400, status, json: async () => value });
export const refused = (status, code, details) => answer(status, { error: { code, ...(details ? { details } : {}) } });
export const link = (connection, name, extra = {}) => ({ connection, name, off: false, desktopCount: 3, configured: true, state: 'ok', errorCode: null, endpoint: `https://10.0.${connection}.5:8006`, tokenId: 'multitap-fixture@pve!broker', userId: 'multitap-fixture@pve',
  revision: String(connection).repeat(32), tokenMoves: true, checkedAt: checked, attemptedAt: null, unavailableCount: 0, vmCount: 3, vmAccess: 'all', powerPrivilege: 'granted', consolePrivilege: 'granted', certificateFailure: null, pinnedCertificate: null, expiresAt: iso(200 * D), expirySource: 'proxmox', ...extra });
export const place = (connection, vmid, extra = {}) => ({ connection, connectionName: { 1: '본사', 2: '지점' }[connection], node: 'pve', vmid, vmName: 'win-' + vmid, status: 'running', copy: false, takenBy: null, consoleReady: true, ...extra });
export const localPc = (id, name, connected = true) => ({ id, kind: 'pc', localPcApproved: true, name, host: { connected, version: '1.1.124' }, connectionModes: { stream: connected } });
export const block = value => 'MULTITAP-CONNECTION-V1:\n' + Buffer.from(JSON.stringify(value)).toString('base64') + '\nEND-MULTITAP-CONNECTION';
export const renewal = value => 'MULTITAP-RENEWAL-V1:\n' + Buffer.from(JSON.stringify(value)).toString('base64') + '\nEND-MULTITAP-RENEWAL';
export const pasted = { endpoint: 'https://10.0.9.5:8006', tokenId: 'multitap-new@pve!broker', secret: '12345678-1234-4123-8123-123456789abc', ca: '' };

// connections: null is a server from before there could be several. routes(path, method, body): the answers of this test, before the usual ones.
export async function open(t, name, { connections = [link(1, '본사'), link(2, '지점', { desktopCount: 0 })], hash = '#/proxmox', pcs = [], found = {}, routes = () => null, edit = null, monitor = {} } = {}) {
  const { user, inventory } = workspaceFixture(), calls = [], state = { connections };
  for (const desktop of inventory.desktops) Object.assign(desktop, { kind: 'vm', pve_conn: 1, former_id: null });
  inventory.desktops.push(...pcs); inventory.fixtureHosts.push(...pcs.map(pc => ({ desktopId: pc.id, connected: pc.host.connected, version: '1.1.124', enrolledAt: iso(-D) })));
  inventory.fixtureHosts.forEach((host, index) => { host.hostId = `00000000-0000-4000-8000-${String(index + 1).padStart(12, '0')}`; });
  const told = () => { if (!state.connections) return { proxmox: inventory.proxmox }; const first = state.connections.find(row => !row.off), { connection, name: _name, off, desktopCount, ...one } = first ?? { configured: false, state: 'unconfigured', revision: null };
    return { proxmox: { ...one, setupScriptSha256: script }, proxmoxConnections: structuredClone(state.connections) }; };
  if (!connections) inventory.proxmox = { ...told().proxmox, ...(() => { const { connection, name: _name, off, desktopCount, ...one } = link(1, null); return one; })(), setupScriptSha256: script };
  edit?.(inventory);
  const f = await loadAdmin(t, 'several-' + name, user, inventory, { hash, monitor, respond: async (url, options) => {
    const path = url.replace('/api/v1/admin', ''), method = options.method ?? 'GET', body = options.body ? JSON.parse(options.body) : null;
    if (method !== 'GET') calls.push([method, path, body]);
    const own = await routes(path, method, body, state, inventory); if (own) return own;
    if (path === '/inventory') return answer(200, { ...inventory, ...told() });
    const numbered = /^\/proxmox(?:\/connections\/(\d+))?\/(sync|status)$/.exec(path);
    if (numbered && state.connections) { const n = numbered[1] ? Number(numbered[1]) : state.connections.find(row => !row.off)?.connection, row = state.connections.find(other => other.connection === n);
      if (row.state === 'error' && method === 'POST') return refused(502, row.errorCode);
      return answer(200, { state: 'ok', count: 3, unavailable: 0, ...told(), localPcs: (found.candidates ?? []).filter(row => row.places.some(at => at.connection === n)) }); }
    if (!state.connections && (path === '/proxmox/sync' || path === '/proxmox/status')) return answer(200, { state: 'ok', count: 3, unavailable: 0, ...told() });
    if (path.startsWith('/desktops/vm-candidates')) return answer(200, { candidates: [], unread: [], ...found, checkedAt: iso(0) });
    return null;
  } });
  const close = f.dialog.close; f.dialog.close = () => { if (!f.dialog.open) return; close(); setImmediate(() => f.dialog.dispatchEvent(new f.window.Event('close'))); };
  const show = f.dialog.showModal; f.dialog.showModal = () => { if (f.dialog.open) throw new Error('InvalidStateError'); show(); };
  // Answers the question that stands there, once it is read; `atOnce`: the second press of a double click.
  const submit = async ({ atOnce = false } = {}) => { if (!atOnce) f.later(); document.querySelector('#modal-form').dispatchEvent(new f.window.Event('submit')); await f.settle(); await f.settle(); };
  const press = async (scope, text) => { f.click(scope, text); await f.settle(); await f.settle(); };
  const type = (field, value) => { const node = f.dialog.querySelector(`[name=${field}]`); assert.ok(node, field); if (node.localName === 'select') f.change(node, value); else node.value = value; };
  return { ...f, state, calls, submit, press, type, inventory, get detail() { return document.querySelector('#detail'); }, buttons: node => [...node.querySelectorAll('button')].map(value => value.textContent), rows: () => [...f.content.querySelectorAll('tr[data-proxmox]')], error: () => document.querySelector('#modal-error').textContent,
    notice: () => document.querySelector('#notice').textContent, banner: () => document.querySelector('#expiry-banner').textContent, asked: path => f.requests.filter(url => url.endsWith(path)).length, go: async page => { f.navigate(page); await f.settle(); },
    todo: text => [...f.content.querySelectorAll('.todo-item')].filter(node => text.test(node.textContent)) };
}
export const cellText = row => [...row.querySelectorAll('td')].map(cell => cell.textContent);
export const requests = extra => ({ requests: [{ requestId: 'r-1', status: 'pending', hostname: 'DESKTOP-NEW', version: '1.1.124', machineUuid: '4c4c4544-0000-1010-8000-000000000233', verificationCode: '7K3-9QX', codeDisplay: 'shown', expiresAt: iso(900000), duplicateRequestIds: [], candidates: [], localPcRegistration: { allowed: true, reason: null, existingDesktopId: null, existingName: null }, ...extra }], pendingCount: 1 });
export async function approval(t, name, vmLookup, label, options = {}) {
  const value = requests({ vmLookup }), f = await open(t, 'approve-' + name, { hash: '#/desktops', monitor: { requests: value.requests }, ...options });
  await f.press(f.content.querySelector('.requests-panel') ?? f.content, label); const same = f.dialog.querySelector('input[type=checkbox]'); if (same) same.checked = true;
  return { ...f, form: () => f.dialog.textContent + [...f.dialog.querySelectorAll('input')].map(node => node.value).join(), approved: () => f.calls.filter(([, path]) => /approve$/.test(path)).map(([, , body]) => body) };
}
