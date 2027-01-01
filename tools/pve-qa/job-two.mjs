// node job-two.mjs: two Proxmox servers that look alike (node `pve`, VM 104 on both) behind one Multitap server. What may never happen is that a button for the
// one's desktop reaches the other's VM: after every step both real VMs are looked at. Then one of them gone, switched off in Multitap, renamed and taken out.
import { enroll, hide, logTo, machines, say, sleep, until } from './machines.mjs'; import { Server, check } from './server.mjs'; import { tinyLinux } from './tiny.mjs';
logTo('job-two'); const { a, b } = machines, both = [a, b], api = '/proxmox/connections';
const tiny = new Map(await Promise.all(both.map(async m => [m, await tinyLinux(m, 104)]))); say('VM 104 on both', [...tiny.values()].map(t => t.uuid)); await Promise.all(both.map(m => m.ssh('qm start 104')));
const s = await new Server().start(); await s.firstAdministrator(); const script = await (await fetch(s.origin + '/setup/proxmox.py')).text();
const setup = async (m, address = '') => { const r = await enroll(m, { script, address }); if (!r.settings) throw Error('setup script: ' + r.text.slice(-500)); hide(r.settings.secret); return r.settings; }, inventory = () => s.ok(s.admin('/inventory'), 'inventory'), code = r => r.body?.error?.code ?? r.status;
const S = new Map(); for (const m of both) S.set(m, await setup(m));

// The first as today, the second beside it.
check('the first connection', (await s.admin('/proxmox', 'PUT', { ...S.get(a), revision: (await inventory()).proxmox.revision })).status === 200); await s.ok(s.admin(`${api}/1/sync`, 'POST', {}), 'sync 1');
let r = await s.admin(api, 'POST', { name: 'Site B', ...S.get(b) }); check('a second one asks for a name for the first', code(r) === 'proxmox_name_required', code(r));
r = await s.admin(api, 'POST', { name: 'Again', firstName: 'Site A', ...S.get(a) }); check('the same address is not a second connection', code(r) === 'proxmox_already_connected', r.body);
r = await s.admin(api, 'POST', { name: 'Again', firstName: 'Site A', ...await setup(a, a.secondUrl) }); check('the same Proxmox at another address is noticed', code(r) === 'proxmox_same_machines', r.body);
r = await s.admin(api, 'POST', { name: 'Site B', firstName: 'Site A', ...S.get(b) }); check('the second connection', r.status === 201 && r.body.connection === 2 && r.body.checked === true, [r.status, r.body?.connection, r.body?.checked, r.body?.errorCode ?? r.body?.error]);
const connections = async () => (await inventory()).proxmoxConnections; say('connections', (await connections()).map(c => [c.connection, c.name, c.state, c.desktopCount, c.endpoint]));

// A Host on each VM 104. Their UUIDs differ, and that is all that tells them apart.
const H = new Map(); for (const [i, m] of both.entries()) {
  const host = await s.hostAsks({ machineUuid: tiny.get(m).uuid, hostname: 'QA-' + m.id.toUpperCase() }), found = await until('its VM is found', async () => { const q = await s.request(host); return q?.vmLookup?.state === 'matched' && q.vmLookup; }, { limit: 90_000, every: 1000 });
  check(`${host.hostname}: found on connection ${i + 1}`, found.vm.connection === i + 1 && found.vm.vmid === 104, found);
  r = await s.admin(`/hosts/requests/${host.id}/approve`, 'POST', { node: found.vm.node, vmid: found.vm.vmid, serverMatch: true, acknowledgeCode: true }); check('without the connection it is not let in', code(r) === 'proxmox_connection_required', code(r));
  r = await s.admin(`/hosts/requests/${host.id}/approve`, 'POST', { connection: i + 1, node: found.vm.node, vmid: found.vm.vmid, serverMatch: true, acknowledgeCode: true }); check('approved', r.status === 200, r.body); await host.settled(); await host.connect(); host.desktop = host.credentials.desktopId; H.set(m, host);
}
check('two desktops', H.get(a).desktop !== H.get(b).desktop, both.map(m => H.get(m).desktop));
const real = async m => /^status: (\w+)/.exec(await m.ssh('qm status 104'))?.[1], since = async m => Number((await m.ssh('cat /proc/$(cat /run/qemu-server/104.pid 2>/dev/null)/stat 2>/dev/null | cut -d" " -f22; true')).trim() || 0), listed = async m => (await s.ok(s.app('/desktops'), 'desktops')).desktops.find(d => d.id === H.get(m).desktop);
// One desktop's button: its VM does it, and the other one's is the same process as before.
async function press(m, action, want) {
  const other = both.find(v => v !== m), was = [await real(other), await since(other)], sent = await s.app(`/desktops/${H.get(m).desktop}/power`, 'POST', { action }); if (!check(`${action} of ${m.id}'s desktop is taken`, sent.status === 202, code(sent))) return;
  await until(action + ' is over', async () => (await s.app(`/desktops/${H.get(m).desktop}/power/tasks/${sent.body.powerTask.id}`)).body?.powerTask?.status === 'stopped', { limit: 150_000 }).catch(e => check(action, false, e.message));
  const now = await until('Proxmox says ' + want, async () => (await real(m)) === want && want, { limit: 30_000 }).catch(() => real(m)), is = [await real(other), await since(other)]; check(`${action}: VM 104 on ${m.id} is ${want}, the one on ${other.id} untouched`, now === want && was.join() === is.join(), { now, was, is });
}
await sleep(40_000); for (const m of both) { await press(m, 'shutdown', 'stopped'); await press(m, 'start', 'running'); } await sleep(40_000); await press(b, 'reboot', 'running');

// b is switched off: a goes on as if nothing were.
await b.off(); const gone = Date.now(), state = async n => (await connections()).find(c => c.connection === n)?.state; await until('told', async () => { await s.app('/desktops'); return (await state(2)) === 'error'; }, { limit: 120_000, every: 1000 }).then(() => check('b gone is told', true, `${((Date.now() - gone) / 1000).toFixed(0)} s`), e => check('b gone is told', false, e.message));
const times = []; for (let i = 0; i < 20; i++) { times.push((await s.app('/desktops')).ms); await sleep(500); } check('the list does not wait for it', Math.max(...times) < 1000, { longest: Math.max(...times) }); check('a is well', (await state(1)) === 'ok', (await listed(a))?.power ?? null);
const began = Date.now(), other = await real(a); r = await s.app(`/desktops/${H.get(a).desktop}/power`, 'POST', { action: other === 'running' ? 'shutdown' : 'start' }); check("a's desktop still has its buttons", r.status === 202, [code(r), Date.now() - began + ' ms']); await until('over', async () => (await real(a)) !== other, { limit: 120_000 }).catch(e => check('it does it', false, e.message));
b.start([], 'serial-two'); await b.ready(); await until('b is back', async () => { await s.app('/desktops'); return (await state(2)) === 'ok'; }, { limit: 120_000, every: 1000 }).then(() => check('b is back', true), e => check('b is back', false, e.message));

// Renamed, switched off and on in Multitap, and taken out while it still has a desktop.
check('renamed', (await s.admin(`${api}/2`, 'PUT', { name: 'Branch office' })).status === 200); check('off', (await s.admin(`${api}/2`, 'PUT', { off: true })).status === 200); r = await s.app(`/desktops/${H.get(b).desktop}/power`, 'POST', { action: 'start' }); check('no power through one that is off', r.status >= 400 && code(r) === 'proxmox_not_configured', code(r));
check('on', (await s.admin(`${api}/2`, 'PUT', { off: false })).status === 200); r = await s.admin(`${api}/2`, 'DELETE', { revision: (await connections()).find(c => c.connection === 2).revision }); check('one with a desktop is not taken out', code(r) === 'proxmox_connection_in_use', r.body);
say('connections', (await connections()).map(c => [c.connection, c.name, c.state, c.desktopCount]));
for (const h of H.values()) h.stop(); await s.stop(); say(check.failed ? `${check.failed} failed` : 'all passed'); process.exit(check.failed ? 1 : 0);
