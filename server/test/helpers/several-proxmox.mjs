// Several Proxmox servers at once, as real HTTPS servers on this machine. On purpose they have the SAME node name and the SAME
// VM IDs: only the SMBIOS UUIDs, the tokens and the certificates differ, so a line that forgets which connection it is about
// asks the wrong one. Each writes down everything it is asked and with which token, and a request with the token of another
// one fails the test, whatever else the test looks at (docs/design-multi-proxmox.md chapter 14).
//
//   const [a, b] = await severalProxmox(t, 2, { vmids: [100, 101] });
//   const ids = connectAll(store, vault, [a, b], actor);   // connections 1 and 2, their VMs, a registered Host each
//   ids(2, 100)                                            // the desktop of VM 100 of the second one
//   await b.set('silent');                                 // ok, silent, slow, refused, denied, broken, certificate
import assert from 'node:assert/strict';
import { createServer } from 'node:https';
import { WebSocketServer } from 'ws';
import { Proxmox } from '../../src/proxmox.mjs';
import { addConnection, connectionList } from '../../src/proxmox-connections.mjs';
import { newToken, tokenHash } from '../../src/security.mjs';
import { nodeCertificate } from '../fixtures/node-certificate.mjs';

// The machine of a VM: k is the number of its Proxmox (1, 2, 3 ...), so the same VM ID is another machine in each.
export const machineUuid = (k, vmid) => `${String(k).padStart(8, '0')}-1234-4234-8234-${String(vmid).padStart(12, '0')}`;
const every = { 'VM.Audit': 1, 'VM.Console': 1, 'VM.PowerMgmt': 1, 'VM.GuestAgent.Audit': 1 };

// k: which one it is; vmids: its VMs, all on `node`. What a test may change at any time: vms (Map of vmid -> { node, name, uuid,
// status, tags, pool, agent, audio0, vga, hostpci0, template, uptime, diskwrite }), rights (what the token may do at /vms),
// keepTasks (an action stays under way until tasks.get(upid) is changed) and answer (seen, req, res) -> true when it answered itself.
export async function fakeProxmox(t, { k = 1, vmids = [100, 101], node = 'pve', status = 'running' } = {}) {
  const own = nodeCertificate('pve' + k + '.fixture.example'), other = nodeCertificate('pve' + k + '.fixture.example');
  const tokenId = `multitap-${k}@pve!broker`, secret = `several-fixture-secret-${k}`, authorization = `PVEAPIToken=${tokenId}=${secret}`;
  const f = { k, node, tokenId, secret, authorization, vms: new Map(), tasks: new Map(), keepTasks: false, rights: { ...every }, agentAnswers: true, answer: null,
    requests: [], strangers: [], consoles: [], mode: 'ok', connections: 0, allowStrangers: false };
  for (const vmid of vmids) f.vms.set(vmid, { node, name: `VM ${vmid} of ${k}`, uuid: machineUuid(k, vmid), status, tags: 'from-' + k, agent: '1', vga: 'std', uptime: 3600, diskwrite: 1e9 });
  let slowMs = 0, tasks = 0;
  const held = new Set();

  // What a request asks for: [what, vmid].
  const meaning = (method, path) => {
    const vm = /^\/nodes\/([^/]+)\/qemu\/(\d+)\/(config|status\/current|status\/(?:start|shutdown|reboot|stop)|agent\/ping|vncproxy|vncwebsocket)$/.exec(path);
    if (vm) return { what: vm[3], node: decodeURIComponent(vm[1]), vmid: Number(vm[2]) };
    const task = /^\/nodes\/([^/]+)\/tasks\/([^/]+)\/(status|log)$/.exec(path);
    if (task) { const upid = decodeURIComponent(task[2]); return { what: 'task/' + task[3], node: decodeURIComponent(task[1]), upid, vmid: Number(upid.split(':')[6]) }; }
    return { what: path.replace(/^\//, '') };
  };
  const note = req => {
    const url = new URL(req.url, 'https://fixture'), path = url.pathname.replace(/^\/api2\/json/, '');
    const seen = { method: req.method, path: path + url.search, query: url.searchParams, authorization: req.headers.authorization, at: performance.now(), ...meaning(req.method, path) };
    f.requests.push(seen);
    if (seen.authorization !== authorization) f.strangers.push(seen);
    return seen;
  };
  const reply = (seen, body) => {
    const vm = seen.vmid === undefined ? undefined : f.vms.get(seen.vmid), here = vm && vm.node === seen.node ? vm : undefined, no = (code = 500) => ({ code, data: null });
    switch (seen.what) {
      case 'version': return { data: { version: '9.0.3' } };
      case 'nodes': if (!f.nodes) break; return { data: f.nodes.map(node => ({ type: 'node', node, status: 'online' })) };
      case 'cluster/resources': return { data: [...f.vms].map(([vmid, value]) => ({ type: 'qemu', vmid, node: value.node, name: value.name, status: value.status, ...(value.template ? { template: 1 } : {}) })) };
      case 'access/permissions': {
        const path = seen.query.get('path');
        return { data: path ? { [path]: f.rights } : { '/vms': f.rights } };
      }
      case 'access/users': return { data: [{ userid: tokenId.split('!')[0], expire: 0 }] };
      case 'config': return here ? { data: { name: here.name, ostype: 'win11', smbios1: 'uuid=' + here.uuid, tags: here.tags, agent: here.agent, digest: 'd' + seen.vmid, ...Object.fromEntries(['pool', 'audio0', 'vga', 'hostpci0', 'template', 'lock'].filter(key => here[key] !== undefined).map(key => [key, here[key]])) } } : no();
      case 'status/current': return here ? { data: { status: here.status, qmpstatus: here.status, cpus: 4, cpu: here.status === 'running' ? 0.25 : 0, maxmem: 8192, mem: here.status === 'running' ? 4096 : 0, uptime: here.status === 'running' ? here.uptime : 0, diskwrite: here.diskwrite } } : no();
      case 'agent/ping': return !here ? no() : !Object.keys(f.rights).some(right => ['VM.Monitor', 'VM.GuestAgent.Audit'].includes(right)) ? no(403) : f.agentAnswers ? { data: { result: {} } } : no();
      case 'vncproxy': return here ? { data: { port: 5901, ticket: 'PVEVNC:fixture-' + k } } : no();
      case 'task/status': { const task = f.tasks.get(seen.upid); return task ? { data: task } : no(400); }
      case 'task/log': return f.tasks.has(seen.upid) ? { data: [{ n: 1, t: 'fixture' }] } : no(400);
    }
    const action = /^status\/(start|shutdown|reboot|stop)$/.exec(seen.what)?.[1];
    if (action && seen.method === 'POST') {
      if (!here) return no();
      const upid = `UPID:${seen.node}:${String(++tasks).padStart(8, '0')}:0000000${k}:00000001:qm${action}:${seen.vmid}:${tokenId}:`;
      seen.body = body; f.tasks.set(upid, f.keepTasks ? { status: 'running' } : { status: 'stopped', exitstatus: 'OK' });
      if (!f.keepTasks) { here.status = action === 'start' || action === 'reboot' ? 'running' : 'stopped'; if (here.status === 'running') here.uptime = 1; }
      return { data: upid };
    }
    if (/^access\/users\/[^/]+\/token\/[^/]+$/.test(seen.what)) return { data: { expire: 0 } };
    return no(501);
  };

  const server = createServer({ cert: own.cert, key: own.key }, async (req, res) => {
    const seen = note(req), chunks = [];
    for await (const chunk of req) chunks.push(chunk);
    if (f.mode === 'silent') { held.add(res); res.on('close', () => held.delete(res)); return; }
    if (slowMs) await new Promise(resolve => setTimeout(resolve, slowMs));
    if (await f.answer?.(seen, req, res)) return;
    const { code = 200, data } = seen.authorization !== authorization || f.mode === 'denied' ? { code: 401, data: null } : f.mode === 'broken' ? { code: 502, data: null } : reply(seen, Buffer.concat(chunks).toString('utf8'));
    if (res.destroyed) return;
    res.writeHead(code, { 'Content-Type': 'application/json' }); res.end(JSON.stringify({ data }));
  });
  server.on('secureConnection', () => { f.connections++; });
  const sockets = new WebSocketServer({ noServer: true });
  server.on('upgrade', (req, socket, head) => {
    const seen = note(req);
    if (seen.authorization !== authorization) { socket.destroy(); return; }
    sockets.handleUpgrade(req, socket, head, ws => { f.consoles.push({ vmid: seen.vmid, ws }); ws.on('error', () => {}); ws.send(Buffer.from('RFB 003.008\n')); });
  });
  const listen = port => new Promise((resolve, reject) => { server.once('error', reject); server.listen(port, '127.0.0.1', () => { server.off('error', reject); resolve(); }); });
  const shut = () => new Promise(resolve => { for (const { ws } of f.consoles) ws.terminate(); server.close(() => resolve()); server.closeAllConnections(); });
  await listen(0);
  const { port } = server.address();
  let listening = true;
  t.after(async () => {
    sockets.close(); if (listening) await shut();
    if (!f.allowStrangers) assert.deepEqual(f.strangers.map(({ method, path, authorization: with_ }) => `${method} ${path} ${with_}`), [], `Proxmox ${k} was asked with the token of another one`);
  });

  // The settings this broker keeps of it. more: other values, for instance another address.
  f.settings = more => ({ endpoint: 'https://127.0.0.1:' + port, tokenId, secret, ca: own.cert, fingerprint: own.fingerprint, expiresAt: null, ...more });
  // ok; silent: takes the connection and never answers; slow: answers after `ms`; refused: nothing listens there; denied: 401
  // to everything; broken: 502 to everything, as a proxy in front of a stopped Proxmox; certificate: not the pinned one any more.
  f.set = async (mode, ms = 0) => {
    if (!['ok', 'silent', 'slow', 'refused', 'denied', 'broken', 'certificate'].includes(mode)) throw Error('unknown mode ' + mode);
    f.mode = mode; slowMs = mode === 'slow' ? ms : 0;
    // What was held stays without an answer: the requests end as they do when a node comes back.
    if (mode !== 'silent') { for (const res of held) res.destroy(); held.clear(); }
    if (mode === 'refused') { if (listening) { listening = false; await shut(); } return; }
    const certificate = mode === 'certificate' ? other : own; server.setSecureContext({ cert: certificate.cert, key: certificate.key });
    if (!listening) { await listen(port); listening = true; } else if (mode === 'certificate') server.closeAllConnections();
  };
  // What was asked: of one kind, and of one VM of it.
  f.asked = (what, vmid) => f.requests.filter(seen => (what === undefined || seen.what === what) && (vmid === undefined || seen.vmid === vmid));
  f.forget = () => { f.requests.length = 0; };
  return f;
}

// `count` of them with the same node name and the same VM IDs; options as fakeProxmox takes them.
export const severalProxmox = (t, count = 2, options = {}) => Promise.all(Array.from({ length: count }, (_, index) => fakeProxmox(t, { ...options, k: index + 1 })));

// Makes the next connection out of a fake and returns its number.
export const connect = (store, vault, fake, name = null, more = {}) => store.transaction(() => addConnection(store, { name, sealed: vault.seal(fake.settings(more)) }));
// Registers a Host for a desktop, as one that was approved.
export function enroll(store, id, uuid, actor = 'fixture') {
  const code = newToken(), token = newToken(); store.issueEnrollment(id, uuid, tokenHash(code), actor);
  const { hostId } = store.consumeEnrollment(tokenHash(code), uuid, { hostname: 'FIXTURE-' + id.slice(0, 40), version: '1.1.124', tokenHash: tokenHash(token) });
  return { hostId, token };
}
// All of them: a connection each (1, 2, 3 ...; names as given), their VMs as desktops and a registered Host in every one.
// Returns ids(k, vmid): the id of that desktop.
export function connectAll(store, vault, fakes, actor = 'fixture', { names = ['본사', '지점', '연구소'], hosts = true } = {}) {
  for (const [index, fake] of fakes.entries()) {
    const n = connect(store, vault, fake, fakes.length > 1 ? names[index] : null);
    assert.equal(connectionList(store).at(-1).n, n);
    store.syncProxmox([...fake.vms].map(([vmid, vm]) => ({ vmid, node: vm.node, name: vm.name, status: vm.status, machineUuid: vm.uuid })), actor, Date.now(), n);
  }
  const ids = (k, vmid) => store.db.prepare('SELECT id FROM desktops WHERE pve_conn=? AND pve_vmid=?').get(k, vmid)?.id;
  if (hosts) for (const [index, fake] of fakes.entries()) for (const [vmid, vm] of fake.vms) enroll(store, ids(index + 1, vmid), vm.uuid, actor);
  return ids;
}

// The real adapter with a shorter patience: a request without an answer ends after `ms` instead of 8 s.
export class QuickProxmox extends Proxmox {
  constructor({ patienceMs = 400, ...options } = {}) { super(options); this.patienceMs = patienceMs; }
  call(config, path, method, body, options = {}) {
    const limit = AbortSignal.timeout(this.patienceMs);
    return super.call(config, path, method, body, { ...options, signal: options.signal ? AbortSignal.any([options.signal, limit]) : limit });
  }
}
