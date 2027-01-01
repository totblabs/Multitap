// Several Proxmox servers in English (docs/i18n.md). This file runs in its own process: the stored choice 'en' is set before
// any console module is imported, as a browser that chose English has it. Nothing of it may be left in Korean.
import test from 'node:test';
import assert from 'node:assert/strict';
const stored = new Map([['multitap-lang', 'en']]);
globalThis.localStorage = { getItem: key => stored.get(key) ?? null, setItem: (key, value) => { stored.set(key, String(value)); }, removeItem: key => { stored.delete(key); } };
const { iso } = await import('./admin-ui-harness.mjs');
const { D, answer, refused, link, place, localPc, block, renewal, pasted, open, cellText, requests } = await import('./admin-several-proxmox-harness.mjs');

const HANGUL = /[ᄀ-ᇿ㄰-㆏가-힯]/, off = link(3, 'Warehouse', { off: true, desktopCount: 1 }), two = () => [link(1, 'Head office'), link(2, 'Branch', { expiresAt: iso(4.5 * D) }), off];
const at = (connection, vmid, extra = {}) => place(connection, vmid, { connectionName: { 1: 'Head office', 2: 'Branch' }[connection], ...extra });
const english = more => inventory => { inventory.users[0].username = 'owner'; ['Work B', 'Linux archive', 'Work A'].forEach((name, index) => { inventory.desktops[index].name = name; }); more?.(inventory); };
// Everything on the page, its window and its dialog. The switch to Korean in the top bar names itself.
const clean = f => { for (const node of [f.content, f.detail, f.dialog, document.querySelector('#notice'), document.querySelector('#expiry-banner')]) if (node) assert.doesNotMatch(node.innerHTML, HANGUL); };
const start = (t, name, options = {}) => open(t, 'en-' + name, { connections: two(), ...options, edit: english(options.edit) });

test('the list, the window of one, and the questions of it', async t => {
  const f = await start(t, 'list', { routes: (path, method) => method === 'PUT' ? refused(409, 'proxmox_connection_busy') : null }); clean(f);
  assert.match(f.content.textContent, /Total 3 · Not in use 1/); assert.deepEqual(f.rows().map(row => [cellText(row)[1], row.querySelector('strong').textContent]), [['Connected', 'Head office'], ['Connected', 'Branch'], ['Not in use', 'Warehouse']]); assert.equal(cellText(f.rows()[1])[6], '5 days left');
  assert.match(f.banner(), /Branch · Proxmox token expires in 5 days/);
  f.rows()[1].dispatchEvent(new f.window.Event('click')); await f.settle(); clean(f);
  for (const text of ['Remove Proxmox server', 'Rename', 'Stop using', 'Renew token', 'Change address']) assert.ok(f.buttons(f.detail).includes(text), text);
  await f.press(f.detail, 'Rename'); clean(f); f.dialog.close(); await f.settle(); await f.press(f.detail, 'Stop using'); clean(f); await f.submit(); assert.match(f.error(), /power action or Console/i); clean(f); f.dialog.close(); await f.settle();
  await f.press(f.detail, 'Remove Proxmox server'); clean(f); f.dialog.close(); await f.settle();
  f.navigate('proxmox'); await f.settle(); f.rows()[2].dispatchEvent(new f.window.Event('click')); await f.settle(); clean(f); assert.ok(f.buttons(f.detail).includes('Use again'));
});
test('adding, and what may come back', async t => {
  const say = async (name, given, text) => { const f = await start(t, 'add-' + name, { connections: [link(1, null)], routes: (path, method) => path === '/proxmox/connections' && method === 'POST' ? given : null });
    await f.press(f.content, 'Add Proxmox server'); clean(f); assert.match(f.dialog.textContent, /For a cluster, one node is enough/);
    f.type('name', 'Annex'); f.type('firstName', 'Head office'); f.type('secretBlock', block(pasted)); await f.submit(); clean(f); assert.match(f.dialog.textContent, text); return f; };
  const same = await say('same', refused(409, 'proxmox_same_machines', { connection: 1, name: 'Head office', same: 12, of: 30, confirm: 'cd'.repeat(16) }), /Probably connected already: Head office.*Of its 30 VMs, 12 are here as well/s); assert.ok(same.buttons(same.dialog).includes('Add anyway'));
  const there = await say('there', refused(409, 'proxmox_already_connected', { connection: 1, name: null }), /already connected|connected already/i); assert.ok(there.buttons(there.dialog).includes('Replace token'));
});
test('local PCs that are VMs, each with its reason', async t => {
  const pcs = [localPc('pc-a', 'Lab 1'), localPc('pc-b', 'Front desk'), localPc('pc-c', 'Lab 2', false), localPc('pc-d', 'Archive', false), localPc('pc-e', 'Support')], row = (desktopId, online, ready, ...places) => ({ desktopId, name: desktopId, kind: 'pc', online, ready, places });
  const f = await start(t, 'link', { hash: '#/overview', pcs, found: { candidates: [row('pc-a', true, true, at(1, 201)), row('pc-b', true, true, at(2, 202)), row('pc-c', false, false, at(2, 203, { status: 'stopped' })), row('pc-d', false, false, at(1, 204), at(2, 204, { status: 'stopped' })), row('pc-e', true, false, at(1, 205, { takenBy: { id: 'pve-205', name: 'Support VM' } }))], unread: [{ connection: 2, name: 'Branch', errorCode: 'proxmox_timeout' }] },
    routes: path => path.endsWith('/link-vm') ? refused(409, 'desktop_in_use', { account: 'kim' }) : null });
  await f.settle(); clean(f); const item = f.todo(/local PCs are VMs/)[0]; assert.match(item.textContent, /5 local PCs are VMs of Head office, Branch/);
  await f.press(item, 'Connect to Proxmox'); clean(f); assert.match(f.dialog.textContent, /Ready to connect \(2\).*Check one by one \(3\)/s); assert.match(f.dialog.textContent, /Couldn't be read: Branch/);
  await f.press(f.dialog, 'Connect 2'); clean(f); assert.match(f.dialog.textContent, /kim is using it/); assert.ok(f.buttons(f.dialog).includes('Disconnect and change'));
});
test('a VM that is gone, one whose number another one has, and keeping a desktop without Proxmox', async t => {
  const lost = inventory => { inventory.desktops.find(d => d.id === 'pve-101').pve_power_error = 'proxmox_vm_not_found'; };
  const gone = await start(t, 'gone', { hash: '#/desktops/pve-101', edit: lost }); clean(gone); await gone.press(gone.detail, 'Find in Proxmox'); clean(gone); assert.match(gone.dialog.textContent, /Not searched, because not in use: Warehouse/);
  await gone.press(gone.dialog, 'Keep as local PC'); clean(gone);
  const taken = [at(1, 102, { node: 'pve-fixture', takenBy: { id: 'pve-102', name: 'Linux archive' } })], swap = await start(t, 'swap', { hash: '#/desktops/pve-101', edit: lost, found: { candidates: [{ desktopId: 'pve-101', name: 'Work A', kind: 'vm', online: true, ready: false, places: taken }] }, routes: path => path.endsWith('/link-vm') ? refused(409, 'vm_already_registered', { id: 'pve-102', name: 'Linux archive', same: false }) : null });
  await swap.press(swap.detail, 'Find in Proxmox'); clean(swap); await swap.press(swap.dialog, 'Change places'); clean(swap); assert.match(swap.dialog.textContent, /the VM of “Linux archive” isn't running at 101/);
  await gone.go('desktops'); clean(gone); assert.ok([...gone.content.querySelectorAll('th')].some(node => node.textContent === 'Proxmox'));
});
test('approving a new Host, with places to choose from, an earlier desktop, and by hand', async t => {
  const pcs = [localPc('pc-off', 'Old PC', false)], panel = f => f.content.querySelector('.requests-panel') ?? f.content, unread = [{ connection: 2, name: 'Branch', errorCode: 'proxmox_timeout' }];
  const many = await start(t, 'pick', { hash: '#/desktops', pcs, monitor: { requests: requests({ vmLookup: { state: 'ambiguous', places: [at(1, 160), at(2, 161, { status: 'stopped' })], unread } }).requests } });
  clean(many); await many.press(panel(many), 'Check and approve'); clean(many); assert.match(many.dialog.textContent, /Earlier desktop.*None.*Old PC · Local PC/s); await many.submit(); clean(many);
  const hand = await start(t, 'hand', { hash: '#/desktops', pcs, monitor: { requests: requests({ vmLookup: { state: 'not_found', unread } }).requests } });
  clean(hand); assert.match(panel(hand).textContent, /Couldn't be read: Branch\.\nNot searched, because not in use: Warehouse\./); await hand.press(panel(hand), 'Enter manually'); clean(hand); hand.dialog.querySelector('input[type=checkbox]').checked = true; hand.type('node', 'pve'); hand.type('vmid', '301'); await hand.submit(); clean(hand); assert.match(hand.error(), /which Proxmox/i);
});
test('home with more than one that fails', async t => {
  const broken = { state: 'error', errorCode: 'proxmox_unreachable' }, f = await start(t, 'fail', { hash: '#/overview', connections: [link(1, 'Head office', broken), link(2, 'Branch', broken), off] });
  clean(f); assert.equal(f.todo(/Head office, Branch/).length, 1); assert.doesNotMatch(f.content.textContent, /Warehouse/);
});
test('the records in English', async () => {
  const { auditEntry } = await import('../admin/js/timeline.js'), known = n => ({ 1: 'Head office', 2: 'Branch' })[n];
  for (const [event, subject] of [['proxmox_connection_added', '2:Branch:10.0.2.5'], ['proxmox_connection_removed', '2:Branch:10.0.2.5'], ['proxmox_connection_off', '2:Branch:-'], ['proxmox_connection_on', '2:Branch:-'], ['proxmox_connection_renamed', '2:Branch:-'], ['desktop_vm_linked', 'pc-1:pve-7:2:pve:301'], ['desktop_kept_as_pc', 'pve-7:pc-1'], ['desktop_vm_relocated', 'pve-7:pve:101:node2:301:1:2'], ['registered_hosts_refreshed', 'n2:5:5:proxmox_unreachable'], ['integration_updated', 'proxmox_sync:2']]) {
    const row = auditEntry({ id: 1, created_at: Date.now(), event, subject, actor: 'server' }, new Map(), new Map(), known); assert.doesNotMatch([row.title, ...row.detail].join(' '), HANGUL, event); assert.ok(row.title, event); }
});
test('renewing a token and a refused one', async t => {
  const own = (expiresAt, extra) => ({ expirySource: 'configured', expiresAt, ...extra }), refusal = { state: 'error', errorCode: 'proxmox_permission_denied' };
  const f = await start(t, 'renew', { hash: '#/proxmox/2', connections: [link(1, 'Head office'), link(2, 'Branch', own(iso(20 * D)))], routes: (path, method, body, state) => method === 'PUT' ? (state.connections = [state.connections[0], { ...state.connections[1], expiresAt: body.expiresAt }], { ok: true, status: 200, json: async () => ({ proxmoxConnections: state.connections }) }) : null });
  await f.press(f.detail, 'Renew token'); clean(f); assert.match(f.dialog.textContent, /Run in the Proxmox Shell of Branch \(https:\/\/10\.0\.2\.5:8006\)/); assert.match(f.dialog.textContent, /does not renew anything on another Proxmox/); assert.doesNotMatch(f.dialog.textContent, /optional/);
  const before = f.requests.length; await f.submit(); clean(f); assert.match(f.error(), /^Proxmox doesn't tell this server the new expiry date\.\nPaste/); assert.equal(f.requests.length, before);
  f.type('renewal', renewal({ tokenId: 'multitap-fixture@pve!broker', expiresAt: '2099-01-01T00:00:00Z' })); await f.submit(); clean(f); assert.equal(f.notice(), 'Saved the expiry date from the shell renewal result.');
  for (const [name, expiresAt, text, not] of [['past', iso(-D), /The token has expired\.\nExtend it with “Renew token”/, /refused/], ['early', iso(90 * D), /deleted, disabled or short of permissions\.\nGet a new one with “Reconnect”/, /expired/], ['none', null, /may be expired, deleted or short/, /has expired/]]) {
    const g = await start(t, 'refused-' + name, { hash: '#/overview', connections: [link(1, 'Head office'), link(2, 'Branch', own(expiresAt, refusal))] }); clean(g); const item = g.todo(/connection error/)[0]; assert.match(item.textContent, text); assert.doesNotMatch(item.textContent, not);
    g.navigate('proxmox'); await g.settle(); g.rows()[1].dispatchEvent(new g.window.Event('click')); await g.settle(); clean(g); assert.match(g.detail.querySelector('.inline-alert.is-error').textContent, text);
  }
});
const set = (values, host) => inventory => { Object.assign(inventory.desktops.find(d => d.id === 'pve-101'), values); if (host) Object.assign(inventory.fixtureHosts.find(row => row.desktopId === 'pve-101'), host); };
const vm = (ready, ...places) => ({ candidates: [{ desktopId: 'pve-101', name: 'Work A', kind: 'vm', online: true, ready, places }], unread: [] }), power = f => f.buttons(f.detail).filter(text => ['Start', 'Restart', 'Shut down'].includes(text));
test('a VM that was moved: what is said while it is off and its Host answers, and after it was linked', async t => {
  const twin = set({ pve_power_status: 'stopped', runsElsewhere: true }), off = at(1, 101, { node: 'pve-fixture', status: 'stopped', copy: true, current: true });
  const f = await start(t, 'twin', { hash: '#/desktops/pve-101', edit: twin, found: vm(true, off, at(2, 301)), routes: path => path.endsWith('/link-vm') ? answer(200, { desktopId: 'pve-101', formerId: null }) : null }); clean(f);
  assert.match(f.content.textContent, /The Host is connected, but its VM is off/); assert.match(f.detail.textContent, /The Host is connected, but this VM is off.*If you moved it to another Proxmox server, press “Find in Proxmox”\./s); assert.deepEqual(power(f), []);
  await f.go('overview'); clean(f); const group = f.content.querySelector('[data-todo=elsewhere]'); assert.match(group.textContent, /1 desktop.*Work A.*VM 101 \(Head office · pve-fixture\)/s);
  await f.press(group, 'Find in Proxmox'); clean(f); assert.match(f.dialog.textContent, /Looks for a VM that was moved to another Proxmox server/); assert.match(f.dialog.textContent, /VM 301 · win-301 \(Branch · pve\)/);
  const row = f.dialog.querySelector('[data-link]'), own = row.querySelector('button'); await f.press(own ? row : f.dialog, own?.textContent ?? 'Connect to Proxmox'); clean(f);
  assert.match(f.notice(), /If the old VM still exists on Head office, don't switch it on, and turn off its “Start at boot” too\./); await f.press(document.querySelector('#notice'), 'OK'); assert.equal(f.notice(), '');
  const one = await start(t, 'twin-one', { hash: '#/desktops/pve-101', edit: twin, connections: [link(1, null)] }); clean(one); assert.match(one.detail.textContent, /The same Windows seems to run somewhere else\. Check whether that is a restored copy\./); assert.doesNotMatch(one.detail.textContent, /Find in Proxmox/);
  const refuse = await start(t, 'twin-start', { hash: '#/desktops/pve-102', routes: path => path === '/desktops/pve-102/power' ? refused(409, 'desktop_runs_elsewhere') : null }); await refuse.press(refuse.detail, 'Start'); clean(refuse); assert.match(refuse.notice(), /same Windows/);
  const apart = await start(t, 'twin-apart', { hash: '#/desktops/pve-101', edit: twin, found: vm(false, off) }); await apart.press(apart.detail, 'Find in Proxmox'); clean(apart); assert.match(apart.dialog.textContent, /The same VM wasn't found running.*isn't connected yet, add that one first/s);
});
test('why a VM is asked about, and what keeps one from being linked', async t => {
  const ask = async (name, found, routes) => { const f = await start(t, 'ask-' + name, { hash: '#/desktops/pve-101', found, routes }); await f.press(f.detail, 'Find in Proxmox'); clean(f); return f; };
  const copy = await ask('copy', vm(false, at(2, 301, { consoleReady: false }), at(1, 101, { node: 'pve-fixture', status: 'stopped', copy: true, current: true }))); assert.match(copy.dialog.textContent, /The same VM exists again, switched off: VM 101.*If that one is a copy, connect this one/s); assert.match(copy.dialog.textContent, /Console isn't available for this VM: no permission, or no display\./);
  const part = await ask('part', { ...vm(false, at(2, 301)), unread: [{ connection: 2, name: 'Branch', errorCode: 'proxmox_lookup_incomplete' }] }); assert.match(part.dialog.textContent, /Not every VM of Branch could be read/); assert.doesNotMatch(part.dialog.textContent, /Couldn't be read|Only partly/);
  const none = await ask('none', { candidates: [], unread: [{ connection: 2, name: 'Branch', errorCode: 'proxmox_lookup_incomplete' }] }); assert.match(none.dialog.textContent, /among the VMs that couldn't be read.*Only partly read: Branch\./s);
  const busy = await ask('busy', vm(true, at(2, 301)), path => path.endsWith('/link-vm') ? refused(409, 'desktop_in_use', { account: 'kim' }) : null), row = busy.dialog.querySelector('[data-link]'), own = row.querySelector('button');
  await busy.press(own ? row : busy.dialog, own?.textContent ?? 'Connect to Proxmox'); clean(busy); assert.match(busy.dialog.textContent, /kim is using it\. Changing it drops the connection briefly\./);
});
test('the words of the questions: where a new block goes, what it replaces, a token past its date, and an earlier desktop', async t => {
  const pin = { state: 'error', errorCode: 'proxmox_certificate_error', certificateFailure: { kind: 'changed' }, fingerprint: 'AA:'.repeat(31) + 'AA' };
  const many = await start(t, 'pin', { hash: '#/proxmox/2', connections: [link(1, 'Head office'), link(2, 'Branch', { ...pin, desktopCount: 0 })] }); clean(many); assert.match(many.detail.querySelector('.pin-changed-alert').textContent, /“Connection settings” tab/);
  await many.press(many.detail, 'Connection settings'); const form = many.detail.querySelector('.pve-raw-form'); form.querySelector('[name=endpoint]').value = 'https://10.0.9.5:8006'; form.dispatchEvent(new many.window.Event('submit')); await many.settle(); clean(many);
  assert.match(many.dialog.textContent, /Open Consoles end\./); assert.match(many.dialog.textContent, /https:\/\/10\.0\.2\.5:8006 → https:\/\/10\.0\.9\.5:8006/);
  const one = await start(t, 'pin-one', { connections: [link(1, null, pin)] }); clean(one); assert.match(one.content.querySelector('.pin-changed-alert').textContent, /“Change connection settings”/);
  const past = await start(t, 'past', { connections: [link(1, 'Head office'), link(2, 'Branch', { expiresAt: iso(-D) })] }); clean(past); assert.match(past.rows()[1].textContent, /Past expiry/);
  const vm = { connection: 2, connectionName: 'Branch', node: 'pve', vmid: 233, name: 'New design', hasExistingHost: false }, monitor = { requests: requests({ vmLookup: { state: 'matched', vm, unread: [] } }).requests }, pcs = [localPc('pc-off', 'Old PC', false)];
  const home = await start(t, 'home', { hash: '#/overview', monitor, pcs }); clean(home); assert.match(home.content.querySelector('[data-todo=requests]').textContent, /VM 233 · New design \(Branch · pve\)/);
  await home.go('desktops'); await home.press(home.content.querySelector('.requests-panel') ?? home.content, 'Check and approve'); clean(home); assert.match(home.dialog.textContent, /The Host is registered anew\./);
});
