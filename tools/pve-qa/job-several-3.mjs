// node job-several-3.mjs: one Proxmox goes away in five ways and the other one must stay quick; then its certificate becomes another.
import { Two, a, api, b, check, short, theCase, times } from './two.mjs'; import { say, sleep, until } from './machines.mjs'; import { X509Certificate } from 'node:crypto'; import { tinyReady } from './tiny.mjs';
const t = await Two.begin('several-3'), { s } = t; await t.first(); const ha = await t.host(a, 104); await t.second();
// Before a desktop of b is registered nothing of it is read: whether it answers is asked all the same while somebody looks.
await theCase('5a a Proxmox without a desktop goes away', async () => {
  const look = async () => (await s.admin('/resources')).body?.proxmoxConditions?.find(c => c.connection === 2), since = at => Math.round((performance.now() - at) / 1000);
  check('no desktop of it, and it is there', (await t.connection(2)).desktopCount === 0 && (await look())?.state === 'ok', await look());
  for (const [name, down, up] of [['b refuses', 'systemctl stop pveproxy', 'systemctl start pveproxy'], ['b is silent', 'iptables -I INPUT -p tcp --dport 8006 -j DROP', 'iptables -D INPUT -p tcp --dport 8006 -j DROP']]) {
    let at = performance.now(); await b.ssh(down); await until(name + ': told as away', async () => (await look())?.state === 'error', { limit: 60_000, every: 1000 });
    const c = await t.connection(2); check(name + ': told as away by itself', c.state === 'error' && c.errorCode === 'proxmox_unreachable', { seconds: since(at), ...(await look()) }); check(name + ': a is told as there', (await t.connection(1)).state === 'ok', await t.told());
    at = performance.now(); await b.ssh(up); await until(name + ': told as there', async () => (await look())?.state === 'ok', { limit: 60_000, every: 1000 }); check(name + ': told as there again by itself', (await t.connection(2)).state === 'ok', { seconds: since(at) });
  }
});
const hb = await t.host(b, 104, { connection: 2 }); await Promise.all([tinyReady(a, 104), tinyReady(b, 104)]); let on = true; const table = {};
const second = async () => (await s.admin('/resources')).body?.proxmox?.connections?.find(c => c.connection === 2);
const round = async name => {
  const seen = {}; say('---- ' + name); for (const [what, ask, options] of [['list in the app', () => s.app('/desktops'), { n: 40, gap: 500, limit: 1000, ...(name === 'both up' ? {} : { once: 3500 }) }], ['administrator list', () => s.admin('/inventory'), { n: 10, limit: 1000 }], ['monitoring', () => s.admin('/resources'), { n: 10, limit: 1500 }], ['power of a', () => s.app(`/desktops/${ha.desktop}/power`), { n: 10, limit: 1500 }], ['power of b', () => s.app(`/desktops/${hb.desktop}/power`), { n: 3 }], ['check of a', () => t.sync(1), { n: 3, limit: 3000 }], ['check of b', () => t.sync(2), { n: 1 }], ['candidates of a', () => s.admin('/desktops/vm-candidates?id=' + ha.desktop), { n: 2 }]]) seen[what] = await times(`${name}: ${what}`, ask, options);
  const began = performance.now(); await t.press(ha, a, 104, on ? 'shutdown' : 'start'); on = !on; seen['a button for a, until done'] = Math.round(performance.now() - began); table[name] = seen;
  say('told', await t.told()); say('b in the app', await t.inApp(hb.desktop)); check(`${name}: a is told as well`, (await t.connection(1)).state === 'ok', await t.told());
  const r = await s.app(`/desktops/${hb.desktop}/power`, 'POST', { action: 'start' }); say(`${name}: a button for b`, short(r), r.ms, 'ms');
};
await theCase('5 one Proxmox away', async () => {
  await round('both up');
  for (const [name, down, up] of [
    ['b refuses (pveproxy stopped)', () => b.ssh('systemctl stop pveproxy'), () => b.ssh('systemctl start pveproxy')],
    ['b hangs (pveproxy held)', () => b.ssh("pkill -STOP -f '^(pveproxy|/usr/bin/pveproxy)'; pgrep -af pveproxy; ps -C pveproxy,'pveproxy worker' -o pid,stat,args"), () => b.ssh("pkill -CONT -f '^(pveproxy|/usr/bin/pveproxy)'")],
    ['b is silent (port dropped)', () => b.ssh('iptables -I INPUT -p tcp --dport 8006 -j DROP'), () => b.ssh('iptables -D INPUT -p tcp --dport 8006 -j DROP')],
    ['b stands still (whole machine)', () => b.ask('stop'), () => b.ask('cont')]]) {
    const began = performance.now(); say('down:', String(await down()).slice(0, 600)); const noticed = until('told as away', async () => (await t.connection(2)).state === 'error', { limit: 120_000, every: 500 }).then(() => Math.round((performance.now() - began) / 1000), e => e.message);
    await round(name); table[name]['told as away after, s'] = await noticed; say('told as away after', await noticed, 's', await second(), (await t.connection(2)).errorCode); check(`${name}: b is told as away`, typeof await noticed === 'number', await noticed);
    await up(); const back = performance.now(); await until('told as there', async () => (await second())?.reachable && (await t.connection(2)).state === 'ok', { limit: 90_000, every: 500 }).then(() => check(`${name}: told as there again by itself`, true, table[name]['told as there after, s'] = Math.round((performance.now() - back) / 1000)), async e => check(`${name}: told as there again by itself`, false, [e.message, await t.told()]));
  }
  // One that never answered is saved all the same, and costs nobody anything.
  let r = await s.admin(api, 'POST', { name: 'Nobody', ...t.settings.get(b), endpoint: 'https://10.77.0.60:8006' }); check('an address where nothing answers is saved, and told', r.status === 201 && r.body.checked === false && r.body.errorCode === 'proxmox_unreachable', [short(r), r.ms + ' ms', r.body?.connection, r.body?.errorCode]); await times('with it: list in the app', () => s.app('/desktops'), { n: 20, gap: 500, limit: 1000 }); await times('with it: monitoring', () => s.admin('/resources'), { n: 5, limit: 1500 });
  say('with it: candidates of a', await s.admin('/desktops/vm-candidates?id=' + ha.desktop).then(v => [v.ms + ' ms', v.body])); r = await s.admin(`${api}/${r.body.connection}`, 'DELETE', { revision: (await t.connection(r.body.connection)).revision }); check('and removed', r.status === 200, short(r));
  if (!on) await t.press(ha, a, 104, 'start', [[b, 104]]); await t.press(hb, b, 104, 'shutdown', [[a, 104]]); await t.press(hb, b, 104, 'start', [[a, 104]]); say('TABLE\n' + JSON.stringify(table, null, 1));
});
await theCase('8 another certificate', async () => {
  const serial = async () => { const p = new X509Certificate(await b.ssh('cat /etc/pve/nodes/pve/pve-ssl.pem')); return [p.serialNumber, p.validFrom, p.validTo]; }, log = async what => { const c = await t.connection(2); say(what, await t.told(), { failure: c.certificateFailure, pinned: c.pinnedCertificate }); };
  const old = { block: t.settings.get(b), serial: await serial() }; say('before', old.serial, { pinned: !!old.block.fingerprint }); let r = await b.ssh('pvecm updatecerts --force 2>&1 && systemctl restart pveproxy'); say(r); await b.ready(); check('renewed by the same authority: another certificate', (await serial())[0] !== old.serial[0], await serial()); r = await t.sync(2); check('and nobody notices', r.status === 200, short(r)); await log('told');
  say(await b.ssh('rm /etc/pve/pve-root-ca.pem /etc/pve/priv/pve-root-ca.key && pvecm updatecerts --force 2>&1 && systemctl restart pveproxy')); await b.ready(); r = await t.checked(2); check('by another authority: refused', r.code === 'proxmox_certificate_error' && r.failure === 'untrusted', r); await log('told'); const list = await t.connections(); check('the error names that one only', list[0].state === 'ok' && !list[0].certificateFailure && list[1].state === 'error' && list[1].errorCode === 'proxmox_certificate_error' && !!list[1].certificateFailure, await t.told());
  check('a is read', (await t.sync(1)).status === 200); r = await s.app(`/desktops/${hb.desktop}/power`, 'POST', { action: 'shutdown' }); check("b's button is refused", r.status >= 400, short(r)); await t.press(ha, a, 104, 'shutdown', [[b, 104]]); await t.press(ha, a, 104, 'start', [[b, 104]]);
  const ca = await b.ssh('cat /etc/pve/pve-root-ca.pem'), { endpoint, tokenId } = old.block; r = await t.put(2, { endpoint, tokenId, ca, revision: (await t.connection(2)).revision }); check('the new authority alone is enough', r.status === 200, short(r)); r = await t.sync(2); check('and it is read again', r.status === 200 && (await t.connection(2)).state === 'ok' && !(await t.connection(2)).certificateFailure, [short(r), await t.told()]);
  await t.press(hb, b, 104, 'shutdown', [[a, 104]]); await t.press(hb, b, 104, 'start', [[a, 104]]);
  // The same where the certificate itself is the trust: an address it does not name.
  const pinned = await t.setup(b, { address: b.secondUrl }); check('the setup script gives a certificate to keep to', !!pinned.fingerprint); r = await t.put(2, { ...pinned, revision: (await t.connection(2)).revision }); check('saved with the other address', r.status === 200, [short(r), r.body?.found, r.body?.total]); check('read', (await t.sync(2)).status === 200); await log('told');
  await b.ssh('iptables -I INPUT -p tcp --dport 8006 -j DROP'); say('the port dropped under a pinned connection', await t.checked(2)); await b.ssh('iptables -D INPUT -p tcp --dport 8006 -j DROP'); await until('back', async () => (await t.checked(2)).state === 'ok', { limit: 30_000 });
  await b.ssh('pvecm updatecerts --force 2>&1 && systemctl restart pveproxy'); await b.ready(); r = await t.checked(2); check('renewed: refused, as another certificate', r.code === 'proxmox_certificate_error' && r.failure === 'changed', r); check('a is not touched by it', (await t.connection(1)).state === 'ok' && !(await t.connection(1)).certificateFailure);
  const fresh = await t.setup(b, { address: b.secondUrl }); r = await t.put(2, { ...fresh, revision: (await t.connection(2)).revision }); check('a new block of the setup script repairs it', r.status === 200 && (await t.sync(2)).status === 200 && (await t.connection(2)).state === 'ok', [short(r), await t.told()]);
});
await t.end();
