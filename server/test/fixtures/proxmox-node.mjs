// A Proxmox node over real TLS, and an administrator signed in to a real server beside it: what the tests of the Proxmox
// connection share (proxmox-connection*.test.mjs). Every request is kept with the token it carried. No OpenSSL, no Proxmox.
import { createServer } from 'node:https';
import { randomBytes } from 'node:crypto';
import { Store } from '../../src/store.mjs';
import { Vault } from '../../src/vault.mjs';
import { Proxmox } from '../../src/proxmox.mjs';
import { buildServer } from '../../src/http.mjs';
import { hashPassword } from '../../src/security.mjs';

export const tokenId = 'multitap-fixture@pve!broker', secret = 'connection-fixture-only-secret';
// What the setup script's role gives (server/setup/proxmox.py role_privs), on /vms for every VM below it.
export const fullRights = { '/vms': { 'VM.Audit': 1, 'VM.PowerMgmt': 1, 'VM.Console': 1, 'VM.GuestAgent.Audit': 1 } };
export const uuidOf = vmid => `12345678-1234-4234-8234-${String(vmid).padStart(12, '0')}`;
export const machine = (vmid, extra = {}) => ({ vmid, node: 'pve-a', name: 'VM ' + vmid, uuid: uuidOf(vmid), status: 'running', ...extra });

// material: a certificate of node-certificate.mjs. vms: what is on it. tokens: { token: secret } it accepts. rights: what
// /access/permissions says of the token. status: an HTTP status every request gets instead (a proxy, a refused token).
export async function proxmoxNode(t, material, { vms = [], tokens = { [tokenId]: secret }, rights = fullRights } = {}) {
  const state = { vms, tokens, rights, status: null, requests: [] };
  const server = createServer({ cert: material.cert, key: material.key }, (req, res) => {
    const auth = req.headers.authorization ?? null, path = req.url.replace('/api2/json', '');
    state.requests.push({ method: req.method, path, auth });
    const answer = (status, data) => { res.writeHead(status, { 'Content-Type': 'application/json' }); res.end(JSON.stringify({ data })); };
    if (state.status) return answer(state.status, null);
    if (!Object.entries(state.tokens).some(([id, value]) => auth === `PVEAPIToken=${id}=${value}`)) return answer(401, null);
    if (path === '/access/permissions?path=%2Fvms') return answer(200, { '/vms': state.rights['/vms'] ?? {} });
    if (path === '/access/permissions') return answer(200, state.rights);
    const may = (vmid, right) => state.rights['/vms/' + vmid] ? Object.hasOwn(state.rights['/vms/' + vmid], right) : !!state.rights['/vms']?.[right];
    if (path === '/cluster/resources?type=vm') return answer(200, state.vms.filter(vm => may(vm.vmid, 'VM.Audit')).map(({ vmid, node, name, status, template }) => ({ type: 'qemu', vmid, node, name, status, template: template ? 1 : 0 })));
    const match = /^\/nodes\/([^/]+)\/qemu\/(\d+)\/(config\?current=1|status\/current)$/.exec(path);
    if (!match || req.method !== 'GET') return answer(501, null);
    if (!may(Number(match[2]), 'VM.Audit')) return answer(403, null);
    const vm = state.vms.find(value => value.node === match[1] && value.vmid === Number(match[2]));
    if (!vm) return answer(500, null);
    return answer(200, match[3] === 'status/current' ? { status: vm.status, cpus: 2, maxmem: 8192, mem: 2048, cpu: 0.1, uptime: 60 }
      : { name: vm.name, smbios1: 'uuid=' + vm.uuid, ostype: 'win11', vga: 'std', ...(vm.template ? { template: 1 } : {}) });
  });
  server.on('tlsClientError', () => {});
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const stop = () => new Promise(resolve => { server.closeAllConnections?.(); server.close(() => resolve()); });
  t.after(stop);
  return Object.assign(state, { endpoint: `https://127.0.0.1:${server.address().port}`, stop, present: next => server.setSecureContext({ cert: next.cert, key: next.key }),
    sent: () => state.requests.map(request => request.auth).filter(Boolean) });
}

// A server with `vmids` registered (a Host on each, assigned to alice) and the first administrator signed in.
// connected: the desktops whose Host is connected, as the relay says it.
export async function adminServer(t, { vmids = [], proxmox = new Proxmox(), proxmoxReadMs, powerOptions } = {}) {
  const origin = 'https://connection-tests.example', password = 'Connection-tests-only-password!';
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), passwordHash = await hashPassword(password), errors = [];
  store.addUser({ name: 'admin', passwordHash, role: 'admin' }); store.addUser({ name: 'alice', passwordHash });
  if (vmids.length) store.syncProxmox(vmids.map(vmid => ({ vmid, node: 'pve-a', name: '데스크톱 ' + vmid, status: 'running', machineUuid: uuidOf(vmid) })), 'fixture');
  for (const vmid of vmids) {
    const code = randomBytes(32).toString('hex');
    store.issueEnrollment('pve-' + vmid, uuidOf(vmid), code, 'fixture');
    store.consumeEnrollment(code, uuidOf(vmid), { hostname: 'fixture-host', version: '1.1.123', tokenHash: randomBytes(32).toString('hex') });
    store.assign('alice', 'pve-' + vmid, 'fixture');
  }
  const server = await buildServer({ store, vault, publicOrigin: origin, proxmox, logger: { error: value => errors.push(value) }, ...(proxmoxReadMs ? { proxmoxReadMs } : {}), ...(powerOptions ? { powerOptions } : {}) });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const connected = new Set(); server.relay.hostConnected = id => connected.has(id);
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  let cookie = '', csrf = '';
  const call = async (path, method = 'GET', data) => {
    const response = await fetch(`http://127.0.0.1:${server.address().port}/api/v1/admin` + path, { method,
      headers: { Cookie: cookie, ...(method !== 'GET' ? { Origin: origin, 'X-CSRF-Token': csrf, 'Content-Type': 'application/json' } : {}) }, body: data === undefined ? undefined : JSON.stringify(data) });
    return { status: response.status, headers: response.headers, body: await response.json() };
  };
  const login = await call('/login', 'POST', { username: 'admin', password });
  cookie = login.headers.get('set-cookie').split(';')[0]; csrf = login.body.csrfToken;
  const connection = () => vault.open(store.setting('proxmox'));
  // Everything that belongs to the desktops and is not a power reading.
  const kept = () => JSON.stringify({ desktops: store.db.prepare('SELECT id,name,description,pve_node,pve_vmid,pve_machine_uuid,pve_available,pve_tags,pve_pool FROM desktops ORDER BY id').all(),
    assignments: store.db.prepare('SELECT * FROM assignments ORDER BY user_id,desktop_id').all(), hosts: store.db.prepare('SELECT * FROM hosts ORDER BY id').all() });
  const places = () => Object.fromEntries(store.db.prepare("SELECT id,pve_node,pve_vmid FROM desktops WHERE kind='vm' ORDER BY id").all().map(row => [row.id, row.pve_vmid === null ? null : row.pve_node + ':' + row.pve_vmid]));
  return { store, vault, server, call, connected, connection, kept, places, errors };
}
