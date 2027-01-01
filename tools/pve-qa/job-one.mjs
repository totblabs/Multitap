// node job-one.mjs: one Proxmox connection, as every installation has it today, through the whole server: the first administrator, the setup command on the real
// Proxmox, the connection, a Host on a real VM's UUID, that VM switched on and off by the app's buttons, and Proxmox gone and back.
import { enroll, hide, logTo, machines, say, sleep, until } from './machines.mjs'; import { Server, check } from './server.mjs'; import { tinyLinux } from './tiny.mjs';
logTo('job-one'); const { a } = machines;
const tiny = await tinyLinux(a, 104); say('VM 104 with a tiny Linux', tiny.uuid); await a.ssh('qm create 100 --name other --memory 64 --kvm 0', { allow: true });
const s = await new Server().start(); await s.firstAdministrator(); say('the first administrator is there');

// Proxmox's shell fetches the script from this server, as the admin console's command does.
const script = await (await fetch(s.origin + '/setup/proxmox.py')).text(), r = await enroll(a, { script }); say(`setup script: ended ${r.ended}`); hide(r.settings.secret);
const connection = async () => (await s.ok(s.admin('/inventory'), 'inventory')).proxmox, { revision } = await connection();
const saved = await s.admin('/proxmox', 'PUT', { ...r.settings, revision }); check('the connection is saved', saved.status === 200, [saved.status, saved.body?.proxmox?.state ?? saved.body]);
const synced = await s.admin('/proxmox/sync', 'POST', {}); check('and checked', synced.status === 200 && synced.body?.proxmox?.state === 'ok', [synced.status, synced.body?.proxmox ?? synced.body]);

const host = await s.hostAsks({ machineUuid: tiny.uuid, hostname: 'QA-104' }); let request = await s.request(host); request = await until('the VM is found', async () => { const q = await s.request(host); return ['matched', 'copy', 'not_found', 'unavailable'].includes(q?.vmLookup?.state) && q; }, { limit: 60_000, every: 1000 }); say('the request', request.vmLookup);
check('the server finds the VM by its UUID', request.vmLookup.vm?.vmid === 104 && request.vmLookup.vm?.node === a.host, request.vmLookup.state);
// The VM is off while its Host asks: to the server that is a copy. It is switched on, as it would be.
if (request.vmLookup.state === 'copy') { await a.ssh('qm start 104'); request = await until('the VM is on', async () => { const q = await s.request(host); return q?.vmLookup?.state === 'matched' && q; }, { limit: 90_000, every: 2000 }); check('once it is on, it is the one', true); }
const approved = await s.admin(`/hosts/requests/${host.id}/approve`, 'POST', { node: request.vmLookup.vm.node, vmid: request.vmLookup.vm.vmid, serverMatch: true, acknowledgeCode: true }); check('approved', approved.status === 200, approved.body);
await host.settled(); await host.connect(); const id = host.credentials.desktopId; say('desktop', id);

const shown = async () => (await s.ok(s.app('/desktops'), 'desktops')).desktops.find(d => d.id === id), real = async () => /^status: (\w+)/.exec(await a.ssh('qm status 104'))?.[1];
check('the app lists it', !!(await until('listed', shown, { limit: 20_000 })), await shown());
async function press(action, want, limit = 150_000) {
  const began = Date.now(), sent = await s.app(`/desktops/${id}/power`, 'POST', { action }); say(action, sent.status, sent.body); if (!check(`${action} is taken`, sent.status === 202, sent.body?.error?.code ?? sent.status)) return;
  const end = await until(action + ' is over', async () => { const task = (await s.app(`/desktops/${id}/power/tasks/${sent.body.powerTask.id}`)).body?.powerTask; return task?.status === 'stopped' && task; }, { limit, every: 500 }).catch(e => ({ error: e.message })); say('   it says', end, `after ${((Date.now() - began) / 1000).toFixed(1)} s`);
  const now = await until('Proxmox says ' + want, async () => (await real()) === want && want, { limit: 30_000 }).catch(() => real()); check(`${action}: the real VM is ${want}`, now === want, now);
}
if ((await real()) !== 'running') await press('start', 'running'); else say('it is on already');
await sleep(45_000); await press('shutdown', 'stopped'); await press('start', 'running'); await sleep(45_000); await press('reboot', 'running', 240_000);
check('the other VM was never touched', (await a.ssh('qm status 100')).includes('stopped'));

// Proxmox away and back.
await a.ssh('systemctl stop pveproxy'); const left = Date.now(), state = async () => (await connection()).state; await until('the server notices', async () => { await s.app('/desktops'); return (await state()) === 'error'; }, { limit: 120_000, every: 1000 }).then(() => check('a Proxmox that is gone is told', true, `${((Date.now() - left) / 1000).toFixed(0)} s`), e => check('a Proxmox that is gone is told', false, e.message));
const without = await s.app('/desktops'); check('the list is there without it', without.status === 200 && without.body.desktops.some(d => d.id === id), `${without.ms} ms`);
await a.ssh('systemctl start pveproxy'); const back = Date.now(); await until('it is back', async () => { await s.app('/desktops'); return (await state()) === 'ok'; }, { limit: 120_000, every: 1000 }).then(() => check('and that it is back', true, `${((Date.now() - back) / 1000).toFixed(0)} s`), e => check('and that it is back', false, e.message));

host.stop(); await s.stop(); say(check.failed ? `${check.failed} failed` : 'all passed'); process.exit(check.failed ? 1 : 0);
