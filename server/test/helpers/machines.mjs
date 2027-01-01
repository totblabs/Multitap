// Desktops and machines over several fake Proxmox servers (several-proxmox.mjs: the same node name and the same VM IDs in
// each), with the broker's own HostRequests and the real Proxmox adapter. Shared by the tests of which machine is which desktop.
import { randomBytes, randomUUID } from 'node:crypto';
import { Store } from '../../src/store.mjs';
import { Vault } from '../../src/vault.mjs';
import { HostRequests } from '../../src/host-requests.mjs';
import { HttpError } from '../../src/errors.mjs';
import { newToken, tokenHash } from '../../src/security.mjs';
import { VmRelocation, readRegisteredInventory } from '../../src/vm-relocate.mjs';
import { keepAsLocalPc, linkVm, vmCandidates } from '../../src/vm-link.mjs';
import { connectionStands, openConnection } from '../../src/proxmox-connections.mjs';
import { addPcDesktop } from '../../src/desktop-kind.mjs';
import { connect, connectAll, machineUuid, QuickProxmox, severalProxmox } from './several-proxmox.mjs';

export const code = value => error => error instanceof HttpError && error.code === value;
export const somePc = 'a1234567-89ab-4def-8123-0123456789ab';
// Every row of every table, by table.
export function dump(store) {
  const tables = store.db.prepare("SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name").all().map(row => row.name);
  return Object.fromEntries(tables.map(name => [name, store.db.prepare(`SELECT * FROM ${name} ORDER BY rowid`).all().map(row => ({ ...row }))]));
}
// A local PC with a row in every table that can hold one: who uses it, its rights and marks, its Host and what that reported,
// its wake addresses, the approved request its Host has not fetched yet, and what is waiting for it.
export function localPc({ store, vault, admin, user }, { uuid = somePc, name = '회계 PC', hostname = 'WORK-PC', description = '3층', fetched = false, now = 1_800_000_000_000 } = {}) {
  const requestId = randomUUID(), id = store.transaction(() => addPcDesktop(store, 'pc-' + requestId, name, now)), hostId = 'host-' + requestId.slice(0, 8), token = newToken(), key = newToken();
  if (description) store.db.prepare('UPDATE desktops SET description=? WHERE id=?').run(description, id);
  store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at,last_seen_at) VALUES(?,?,?,?,?,?,?,?)').run(hostId, id, tokenHash(token), hostname, uuid, '1.1.124', now, now + 5);
  store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(id, hostId, uuid, now, admin);
  store.db.prepare(`INSERT INTO pc_wake(desktop_id,host_id,adapters,reported_at) VALUES(?,?,'[]',?)`).run(id, hostId, now);
  const username = store.db.prepare('SELECT username FROM users WHERE id=?').get(user).username; store.assign(username, id, admin);
  store.updateAssignmentPolicy(username, id, { clipboardPolicy: { textToRemote: true, textToLocal: true, filesToRemote: true, filesToLocal: false }, devicePolicy: { drives: true, printers: false, usbDevices: true, smartCards: false, serialPorts: false } }, admin);
  store.setFavorite(user, id, true); store.markUsed(user, id, now + 9); store.setFavorite(admin, id, true);
  const group = store.desktopGroups(user)[0]?.id ?? store.replaceDesktopGroups(user, [{ name: '업무' }]) ?? null; store.setDesktopGroup(user, id, typeof group === 'string' ? group : store.desktopGroups(user)[0].id);
  store.db.prepare("INSERT INTO usage_connections(session_id,user_id,desktop_id,desktop_name,mode,started_at,last_seen_at,ended_at) VALUES(?,?,?,'Then','stream',?,?,?)").run('s-' + id, user, id, now, now, now);
  store.db.prepare("INSERT INTO host_diagnostics(host_id,received_at,report) VALUES(?,?,'{}')").run(hostId, now);
  const sealed = fetched ? null : vault.seal({ kind: 'host-request-v1', requestId, credentials: { hostId, hostToken: token, desktopId: id } });
  store.db.prepare("INSERT INTO host_requests(id,key_hash,hostname,machine_uuid,version,status,created_at,expires_at,decided_at,desktop_id,host_id,credentials_sealed,decision_actor) VALUES(?,?,?,?,'1.1.124',?,?,?,?,?,?,?,?)")
    .run(requestId, tokenHash(key), hostname, uuid, fetched ? 'rejected' : 'approved', now, Date.now() + 600000, now, id, hostId, sealed, admin);
  return { id, uuid, token, hostId, requestId, key, now, name };
}
// The assignments of a desktop, by account.
export const people = (store, id) => store.db.prepare('SELECT u.username,a.clipboard_permissions AS clipboard,a.rdp_redirections AS devices,a.favorite,a.last_used_at AS used,a.group_id AS grouped,a.via_admin AS marks FROM assignments a JOIN users u ON u.id=a.user_id WHERE a.desktop_id=? ORDER BY u.username').all(id).map(row => ({ ...row }));
// count: how many Proxmox servers there are; connected: how many of them from the start. hosts: a registered Host on each VM.
export async function machines(t, { count = 2, connected = count, vmids = [100, 101], hosts = false, online = new Set(), relay = null, patienceMs = 400, options = {} } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)); let clock = Date.now(); t.after(() => store.close());
  const admin = store.addUser({ name: 'machine-admin', role: 'admin', passwordHash: 'fake-no-login' }), user = store.addUser({ name: 'machine-user', role: 'user', passwordHash: 'fake-no-login' });
  const fakes = await severalProxmox(t, count, { vmids }), ids = connectAll(store, vault, fakes.slice(0, connected), admin, { hosts }), changed = [];
  // Without Hosts the inventory rows are of nobody; most tests look at VMs no row has.
  if (!hosts) store.db.prepare('DELETE FROM desktops').run();
  store.keepSetting('proxmox_initialized', '1');
  const proxmox = new QuickProxmox({ patienceMs });
  const relocation = new VmRelocation({ store, proxmox, now: () => clock });
  const requests = new HostRequests({ store, vault, proxmox, now: () => clock, hostOnline: id => online.has(id), changed: list => changed.push(list ?? []), lookupWaitMs: 3000, ...options });
  const m = { requests, relay, relocation, readMs: 6000, endMs: 500 }, authorize = () => admin;
  const f = { store, vault, admin, user, fakes, ids, proxmox, requests, relocation, m, online, changed, authorize, now: () => clock, tick: ms => { clock += ms; },
    add: (fake, name) => connect(store, vault, fake, name),
    pc: more => localPc(f, more),
    candidates: (query = {}) => vmCandidates(m, query),
    link: (id, place, more = {}) => linkVm(m, id, { connection: place[0], node: 'pve', vmid: place[1], ...more }, authorize),
    back: (id, more = {}) => keepAsLocalPc(m, id, { confirm: true, ...more }, authorize),
    // A Host asks; `shown`: its window shows the code, so its machine is heard.
    ask(machine = somePc, hostname = 'WORK-PC', shown = true) { const input = { requestKey: newToken(), hostname, machineUuid: machine, version: '1.1.124' }; return { input, id: requests.create(input, 'fixture', shown).requestId }; },
    hear: request => requests.status({ requestId: request.id, requestKey: request.input.requestKey }, 'fixture', true),
    // What the list shows, read after the Host was heard without a pause.
    async listed(request) { f.tick(1000); f.hear(request); const started = (await requests.pendingResolved()).requests.find(row => row.requestId === request.id); f.hear(request); return started && requests.pending().requests.find(row => row.requestId === request.id); },
    approve: (request, input) => requests.approve(request.id, { acknowledgeCode: true, ...input }, authorize),
    approvePc: (request, input = {}) => requests.approveLocalPc(request.id, { name: '회계 PC', acknowledgeCode: true, acknowledgeUnlinked: true, ...input }, authorize),
    // One round of reading the registered VMs of a connection (power.mjs, the administrator's check).
    async round(n, { force = true } = {}) {
      const { revision, value: config } = openConnection(f, n), read = await readRegisteredInventory({ proxmox, relocation, store, conn: n, config, revision, targets: store.registeredVmTargets(n), force });
      if (connectionStands(store, n, revision)) store.refreshRegisteredVms(n, read.targets, read.vms, admin, () => {}, clock); return read.relocations;
    },
    row: id => { const row = store.db.prepare('SELECT * FROM desktops WHERE id=?').get(id); return row && { ...row }; },
    rows: () => store.db.prepare('SELECT id,kind,name,pve_conn,pve_vmid FROM desktops ORDER BY kind,pve_conn,pve_vmid').all().map(row => row.kind === 'vm' ? `${row.id} ${row.pve_conn}:${row.pve_vmid} ${row.name}` : `${row.id} ${row.name}`),
    events: name => store.db.prepare('SELECT subject FROM audit_events WHERE event=? ORDER BY id').all(name).map(row => row.subject),
    // Refused with this code, and no table says anything else than before.
    async refused(promise, expected) { const before = JSON.stringify(dump(store)); let caught; try { await promise(); } catch (error) { caught = error; } if (caught?.code !== expected) throw Error(`expected ${expected}, got ${caught?.code ?? caught?.stack ?? 'no refusal'}`); if (JSON.stringify(dump(store)) !== before) throw Error(expected + ': something was changed'); return caught; },
  };
  return f;
}
export { machineUuid };
