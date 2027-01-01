// An administrator signed in to a real server (proxmox-node.mjs) with several fake Proxmox servers connected
// (helpers/several-proxmox.mjs: the same node name and the same VM IDs in each): what the tests of their life share.
import assert from 'node:assert/strict';
import { adminServer } from './proxmox-node.mjs';
import { connectAll, severalProxmox } from '../helpers/several-proxmox.mjs';
import { connectionList, sealedConnection, syncKey, tokenKey } from '../../src/proxmox-connections.mjs';

// What the page sends for a Proxmox: the block its setup command prints.
export const pasted = (fake, extra = {}) => { const { endpoint, tokenId, secret, ca, fingerprint } = fake.settings(); return { endpoint, tokenId, secret, ca, fingerprint, ...extra }; };
export const refused = answer => [answer.status, answer.body.error?.code];
// A moment that has to come: a request that is held, for instance.
export async function until(condition) { for (const limit = performance.now() + 15000; !condition();) { assert.ok(performance.now() < limit, 'it never came: ' + condition); await new Promise(resolve => setTimeout(resolve, 5)); } }
// connected: how many of `count` are connections from the start; the others can be added. hosts: a registered Host on every VM.
export async function several(t, { count = 2, connected = count, hosts = true, vmids = [100, 101], ...options } = {}) {
  const fakes = await severalProxmox(t, count, { vmids }), admin = await adminServer(t, options), { store, vault, call } = admin;
  const ids = connectAll(store, vault, fakes.slice(0, connected), 'fixture', { hosts });
  store.keepSetting('proxmox_initialized', '1');
  const list = async () => (await call('/inventory')).body.proxmoxConnections, entry = async n => (await list()).find(row => row.connection === n);
  const version = () => store.db.prepare('PRAGMA user_version').get().user_version;
  const audited = prefix => store.db.prepare('SELECT event,subject FROM audit_events WHERE event GLOB ? ORDER BY id').all(prefix).map(row => row.event + ' ' + row.subject);
  // The registered VMs are read all the time (power.mjs): what that keeps of them is no change of anybody's.
  const read = new Set(['pve_power_status', 'pve_power_checked_at', 'pve_power_error', 'pve_seen_at', 'pve_machine_checked_at', 'pve_tags', 'pve_pool']);
  const kept = rows => rows.map(row => Object.fromEntries(Object.entries(row).filter(([key]) => !read.has(key))));
  // Everything a change of one connection leaves alone in another: its settings, its desktops, who has them, their Hosts.
  const of = n => JSON.stringify([sealedConnection(store, n), store.setting(syncKey(n)), store.setting(tokenKey(n)), kept(store.db.prepare('SELECT * FROM desktops WHERE pve_conn=? ORDER BY id').all(n)),
    store.db.prepare('SELECT a.* FROM assignments a JOIN desktops d ON d.id=a.desktop_id WHERE d.pve_conn=? ORDER BY a.user_id,a.desktop_id').all(n), store.db.prepare('SELECT h.* FROM hosts h JOIN desktops d ON d.id=h.desktop_id WHERE d.pve_conn=? ORDER BY h.id').all(n)]);
  // The whole database but sign-ins and times that only tell of looking.
  const all = () => JSON.stringify(['settings', 'desktops', 'assignments', 'hosts', 'host_requests', 'audit_events'].map(table => kept(store.db.prepare(`SELECT * FROM ${table} ORDER BY rowid`).all())).concat([[version()]]));
  const unchanged = async (action, message) => { const before = all(), answer = await action(); assert.equal(all(), before, message ?? 'nothing was saved'); return answer; };
  return { ...admin, fakes, ids, list, entry, version, audited, of, all, unchanged, numbers: () => connectionList(store).map(({ n }) => n) };
}
