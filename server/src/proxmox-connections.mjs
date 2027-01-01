import { HttpError } from './errors.mjs';

// The Proxmox servers this broker knows (docs/design-multi-proxmox.md chapter 2). The only file that knows under which
// settings a connection is kept: everything else asks here, with the number of the connection (desktops.pve_conn).
//
// Connection 1 has the settings a broker with a single connection always had, so a server that never gets a second one is
// read by released brokers as before. The others have the same three with their number behind it:
//   proxmox               address, token and certificate, sealed
//   proxmox_sync          what the last check found
//   proxmox_token_status  when the token expires
// proxmox_connections (not sealed, nothing secret) has the names, which ones are not used for now, and the next number. It
// is written first when there is something to say: without it there is connection 1 without a name.
//
// A number is never given again and never moved to another connection: pages that are open, the audit log and backups name a
// Proxmox by it.
export const maxConnections = 16;
const listSetting = 'proxmox_connections', kept = { sealed: 'proxmox', sync: 'proxmox_sync', token: 'proxmox_token_status' };
const validNumber = n => Number.isSafeInteger(n) && n >= 1;
const keyOf = (what, n) => { if (!validNumber(n)) throw new HttpError(400, 'invalid_proxmox_connection'); return n === 1 ? kept[what] : `${kept[what]}:${n}`; };
export const syncKey = n => keyOf('sync', n);
export const tokenKey = n => keyOf('token', n);
const inTransaction = store => { if (!store.db.isTransaction) throw Error('transaction_required'); };

function stored(store) {
  let value = null; try { value = JSON.parse(store.setting(listSetting) ?? 'null'); } catch { /* Damaged: the numbers are in the keys of the settings. */ }
  const items = value?.items && typeof value.items === 'object' && !Array.isArray(value.items) ? value.items : {};
  return { next: validNumber(value?.next) ? value.next : 2, items };
}
// Every connection there is, by number: [{ n, name, off }]. name: null until somebody gave it one. off: kept, but neither
// read nor used ("쓰지 않음").
export function connectionList(store) {
  const { items } = stored(store);
  return store.db.prepare("SELECT key FROM settings WHERE key='proxmox' OR key GLOB 'proxmox:[1-9]*'").all()
    .map(({ key }) => key === 'proxmox' ? 1 : Number(key.slice(8))).filter(validNumber).sort((a, b) => a - b)
    .map(n => ({ n, name: typeof items[n]?.name === 'string' && items[n].name ? items[n].name : null, off: items[n]?.off === true }));
}
export const connectionOf = (store, n) => connectionList(store).find(connection => connection.n === n) ?? null;
// The connections that are read and used.
export const usedConnections = store => connectionList(store).filter(({ off }) => !off);
export const anyConnection = store => connectionList(store).length > 0;

// The settings of a connection as they are stored; undefined without it. Whoever reads Proxmox keeps this text and compares
// it again before it writes what it read: another one means other settings.
export const sealedConnection = (store, n) => store.setting(keyOf('sealed', n));
// { n, revision, value } of a connection that can be used now. One that is not there or not used is "not configured", a code
// every released app knows. An administrator's own check of one that is switched off passes `evenOff`.
export function openConnection({ store, vault }, n, { evenOff = false } = {}) {
  const revision = validNumber(n) ? sealedConnection(store, n) : undefined;
  if (!revision || !vault || (!evenOff && connectionOf(store, n)?.off)) throw new HttpError(409, 'proxmox_not_configured');
  // Sealed with another key (a backup without it): only this connection is out of use.
  let value; try { value = vault.open(revision); } catch { throw new HttpError(503, 'proxmox_settings_unreadable'); }
  return { n, revision, value };
}
// The settings a read was made with are still those of its connection, and it is still used.
export const connectionStands = (store, n, revision) => !!revision && sealedConnection(store, n) === revision && connectionOf(store, n)?.off === false;
// The connection of a VM desktop; null for a local PC, or when there is no such desktop.
export const desktopConnection = (store, id) => store.db.prepare("SELECT pve_conn FROM desktops WHERE id=? AND kind='vm' AND pve_vmid IS NOT NULL").get(id)?.pve_conn ?? null;

// --- names ---------------------------------------------------------------------
export function connectionName(value) {
  const name = typeof value === 'string' ? value.normalize('NFC').trim() : '';
  if (!name || [...name].length > 40 || /[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]/u.test(name)) throw new HttpError(400, 'invalid_proxmox_name');
  return name;
}
const sameName = (a, b) => a !== null && b !== null && a.toLowerCase() === b.toLowerCase();
function assertNameFree(list, name, n) { if (list.some(connection => connection.n !== n && sameName(connection.name, name))) throw new HttpError(409, 'proxmox_name_taken'); }

// --- changes, all inside the caller's transaction ------------------------------------
function keep(store, { next, items }) { store.keepSetting(listSetting, JSON.stringify({ next, items })); }
// Saves the settings of a connection that is there: what was read with the old ones says nothing about these. `sync`: what
// the check before saving found, if there was one.
export function saveConnection(store, n, sealed, { sync = { state: 'unchecked' } } = {}) {
  inTransaction(store);
  store.keepSetting(keyOf('sealed', n), sealed); store.keepSetting(syncKey(n), JSON.stringify(sync)); store.keepSetting(tokenKey(n), '{}');
  store.silentVmRounds.delete(n);
}
// A new connection; returns its number. From the second one on, the database says that it is newer (20): a broker that does
// not know the numbers would look for the VMs of connection 2 in Proxmox 1, and switch on whatever has their number there.
export function addConnection(store, { name = null, sealed, sync }) {
  inTransaction(store);
  const list = connectionList(store), { next, items } = stored(store);
  if (list.length >= maxConnections) throw new HttpError(409, 'proxmox_connections_full');
  // Without a list there has been connection 1 at most. What the keys say counts more than a damaged list.
  const n = !list.length && store.setting(listSetting) === undefined ? 1 : Math.max(next, 2, ...list.map(connection => connection.n + 1), ...Object.keys(items).map(Number).filter(validNumber).map(value => value + 1));
  if (name !== null) assertNameFree(list, name, n);
  saveConnection(store, n, sealed, sync ? { sync } : {});
  if (n > 1) {
    keep(store, { next: n + 1, items: { ...items, [n]: { name } } });
    if (store.db.prepare('PRAGMA user_version').get().user_version < 20) store.db.exec('PRAGMA user_version=20');
  } else if (name !== null) keep(store, { next: 2, items: { ...items, 1: { name } } });
  return n;
}
export function renameConnection(store, n, name) {
  inTransaction(store);
  const list = connectionList(store), { next, items } = stored(store);
  if (!list.some(connection => connection.n === n)) throw new HttpError(404, 'proxmox_connection_not_found');
  assertNameFree(list, name, n); keep(store, { next, items: { ...items, [n]: { ...items[n], name } } });
}
export function useConnection(store, n, used) {
  inTransaction(store);
  const { next, items } = stored(store); if (!connectionOf(store, n)) throw new HttpError(404, 'proxmox_connection_not_found');
  const { off: _before, ...item } = items[n] ?? {};
  keep(store, { next, items: { ...items, [n]: { ...item, ...(used ? {} : { off: true }) } } });
  store.silentVmRounds.delete(n);
}
// The last one stays: without any Proxmox no desktop could be registered, a local PC neither. The caller has seen to the
// desktops of this one.
export function removeConnection(store, n) {
  inTransaction(store);
  const list = connectionList(store), { next, items } = stored(store);
  if (!list.some(connection => connection.n === n)) throw new HttpError(404, 'proxmox_connection_not_found');
  if (list.length === 1) throw new HttpError(409, 'proxmox_last_connection');
  if (store.db.prepare('SELECT 1 FROM desktops WHERE pve_conn=? AND pve_vmid IS NOT NULL').get(n)) throw new HttpError(409, 'proxmox_connection_in_use');
  for (const key of [keyOf('sealed', n), syncKey(n), tokenKey(n)]) store.db.prepare('DELETE FROM settings WHERE key=?').run(key);
  const { [n]: _gone, ...left } = items; keep(store, { next: Math.max(next, n + 1), items: left });
  store.silentVmRounds.delete(n);
}
