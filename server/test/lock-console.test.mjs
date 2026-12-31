// lock-console-v1: a locked PC's own lock screen as its Console. Real loopback HTTP and WebSockets, memory Store; the Host is this
// test's own connection and speaks the RFB the real one does (lock_console_rfb.hpp). No Windows, no Proxmox, no real credential.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer, request } from 'node:http';
import { once } from 'node:events';
import { randomBytes, randomUUID } from 'node:crypto';
import WebSocket from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { normalizeServerAccess } from '../update/server-access-policy.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

const origin = 'https://lock-console.invalid';
const uuid = index => `a1234567-89ab-cdef-8123-0123456789a${index}`;
const locked = { service: true, interactiveSession: true, streaming: false, virtualDisplayReady: true, consoleRecoverySupported: true, consoleRecoveryAvailable: false, consoleRecoveryReason: 'windows_session_locked', monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };
const open = { ...locked, streaming: true, consoleRecoveryReason: 'console_ready' };
const hello = (more = { force: 'pc-power-force-v1', lockConsole: 'lock-console-v1' }) => ({ type: 'host.power.hello', protocol: 'pc-power-v1', actions: ['shutdown', 'reboot'], wake: [], ...more });
const soon = async (read, label) => { for (let i = 0; i < 400; i++) { const value = await read(); if (value) return value; await new Promise(resolve => setTimeout(resolve, 5)); } assert.fail('Timed out waiting for ' + label); };

async function fixture(t, { waitMs = 3000 } = {}) {
  const reservation = createServer(); await new Promise(resolve => reservation.listen(0, '127.0.0.1', resolve));
  const port = reservation.address().port; await new Promise(resolve => reservation.close(resolve));
  const access = normalizeServerAccess({ protocol: 'server-access-v1', primaryOrigin: origin, https: { enabled: true, origin, mode: 'proxy', listenHost: '127.0.0.1', listenPort: port },
    http: { enabled: false, origin: null, listenHost: '127.0.0.1', listenPort: port }, trustedProxies: ['127.0.0.1'] });
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), tokens = {}, now = Date.now(), proxmoxAsked = [];
  for (const name of ['alice', 'bobby']) { store.addUser({ name, passwordHash: 'synthetic-only' }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), now, 3600000, 'client'); }
  const pcs = Object.fromEntries(['tower', 'other'].map((name, index) => [name, { id: 'pc-' + uuid(index), token: newToken(), hostId: randomUUID(), uuid: uuid(index) }]));
  for (const [name, pc] of Object.entries(pcs)) {
    store.db.prepare("INSERT INTO desktops(id,name,kind,description,os,enabled,created_at) VALUES(?,?,'pc','fixture','Windows',1,?)").run(pc.id, name.toUpperCase(), now);
    store.db.prepare('INSERT INTO hosts(id,desktop_id,token_hash,hostname,machine_uuid,version,created_at) VALUES(?,?,?,?,?,?,?)').run(pc.hostId, pc.id, tokenHash(pc.token), name, pc.uuid, '1.1.121', now);
    store.db.prepare('INSERT INTO local_pc_approvals(desktop_id,host_id,machine_uuid,approved_at,actor) VALUES(?,?,?,?,?)').run(pc.id, pc.hostId, pc.uuid, now, 'fixture');
  }
  store.replaceVmAssignments('alice', [pcs.tower.id], 'fixture');
  const asked = name => async () => { proxmoxAsked.push(name); throw Error('Proxmox was asked about a PC'); };
  const server = await buildServer({ store, vault, publicOrigin: origin, accessConfig: access, trustedProxies: access.trustedProxies, initialSetupOptions: { announce: () => {} },
    proxmox: { inventory: async () => [], consoleSnapshot: asked('snapshot'), openConsole: asked('open') },
    relayOptions: { authorizationMs: 20, heartbeatMs: 3600000, lockConsoleOptions: { waitMs } }, logger: { error: value => assert.fail(JSON.stringify(value)) } });
  await new Promise(resolve => server.listen(port, '127.0.0.1', resolve));
  t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const proxied = { Host: new URL(origin).host, 'X-Forwarded-Proto': 'https' };
  const call = (path, { method = 'GET', data, form, as, cookie, csrf } = {}) => new Promise((resolve, reject) => {
    const bytes = form !== undefined ? Buffer.from(form) : data !== undefined ? Buffer.from(JSON.stringify(data)) : null;
    const req = request({ hostname: '127.0.0.1', port, path, method, headers: { ...proxied, Origin: origin, ...(as ? { Authorization: 'Bearer ' + tokens[as] } : {}), ...(cookie ? { Cookie: cookie } : {}), ...(csrf ? { 'X-Multitap-Console-CSRF': csrf } : {}),
      ...(bytes ? { 'Content-Type': form !== undefined ? 'application/x-www-form-urlencoded' : 'application/json', 'Content-Length': bytes.length } : {}) } }, res => {
      const chunks = []; res.on('data', part => chunks.push(part)); res.on('end', () => { const text = Buffer.concat(chunks).toString(); resolve({ status: res.statusCode, headers: res.headers, body: res.headers['content-type']?.startsWith('application/json') ? JSON.parse(text) : null }); });
    }); req.on('error', reject); req.end(bytes);
  });
  const id = pcs.tower.id;
  async function host({ name = 'tower', capabilities = locked, said = hello() } = {}) {
    const ws = new WebSocket(`ws://127.0.0.1:${port}/api/v1/hosts/channel`, { headers: { ...proxied, Authorization: 'Host ' + pcs[name].token, 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
    const heard = []; ws.on('message', data => heard.push(JSON.parse(data.toString()))); ws.on('error', () => {});
    await once(ws, 'open'); t.after(() => ws.terminate());
    ws.say = value => ws.send(JSON.stringify(value));
    ws.take = type => soon(() => { const index = heard.findIndex(value => value.type === type); return index < 0 ? null : heard.splice(index, 1)[0]; }, type);
    ws.count = type => heard.filter(value => value.type === type).length;
    ws.tell = async value => { ws.say({ type: 'host.capabilities', capabilities: value }); await ws.take('host.capabilities.ack'); };
    if (said) ws.say(said);
    await ws.tell(capabilities);
    return ws;
  }
  const dial = (consoleId, token = pcs.tower.token) => new WebSocket(`ws://127.0.0.1:${port}/api/v1/hosts/consoles/${consoleId}`, { headers: { ...proxied, Authorization: 'Host ' + token }, perMessageDeflate: false });
  const listed = async (as = 'alice') => (await call('/api/v1/desktops', { as })).body.desktops.find(row => row.id === id);
  async function page(as = 'alice') {
    const issued = await call(`/api/v1/desktops/${id}/console-webview`, { method: 'POST', data: {}, as });
    if (issued.status !== 200) return issued;
    const attached = await call(issued.body.path, { method: 'POST', form: 'code=' + issued.body.code }); assert.equal(attached.status, 303);
    const cookie = attached.headers['set-cookie'][0].split(';')[0], session = await call('/console/api/session', { cookie });
    return { cookie, csrf: session.body.csrfToken };
  }
  const connect = auth => call(`/console/api/desktops/${id}/connect`, { method: 'POST', data: {}, cookie: auth.cookie, csrf: auth.csrf });
  function screen(grant, auth) {
    const ws = new WebSocket(`ws://127.0.0.1:${port}${grant.wsPath}`, { headers: { ...proxied, Origin: origin, Cookie: auth.cookie }, perMessageDeflate: false });
    ws.bytes = Buffer.alloc(0); ws.on('message', (data, binary) => { if (binary) ws.bytes = Buffer.concat([ws.bytes, data]); }); ws.on('error', () => {});
    ws.over = new Promise(resolve => ws.on('close', (code, reason) => resolve([code, String(reason)])));
    ws.read = async (count, label) => { await soon(() => ws.bytes.length >= count, label); const part = ws.bytes.subarray(0, count); ws.bytes = ws.bytes.subarray(count); return part; };
    t.after(() => ws.terminate());
    return ws;
  }
  const audit = () => store.auditLog().filter(row => String(row.event).startsWith('console_')).map(row => [row.event, typeof row.subject === 'string' && row.subject.startsWith('{') ? JSON.parse(row.subject) : row.subject]);
  return { store, relay: server.relay, tokens, pcs, id, call, host, dial, listed, page, connect, screen, audit, proxmoxAsked };
}

// The Host's side of RFB: what lock_console_rfb.hpp says, for a picture of 4 by 3.
async function serve(ws) {
  let bytes = Buffer.alloc(0); ws.on('message', data => { bytes = Buffer.concat([bytes, data]); }); ws.on('error', () => {});
  ws.over = new Promise(resolve => ws.on('close', (code, reason) => resolve([code, String(reason)])));
  const read = async (count, label) => { await soon(() => bytes.length >= count, label); const part = bytes.subarray(0, count); bytes = bytes.subarray(count); return part; };
  if (ws.readyState !== WebSocket.OPEN) await once(ws, 'open', { signal: AbortSignal.timeout(2000) });
  ws.send('RFB 003.008\n', { binary: true }); assert.equal(String(await read(12, 'the version')), 'RFB 003.008\n');
  ws.send(Buffer.from([1, 1])); assert.equal((await read(1, 'the security type'))[0], 1); ws.send(Buffer.alloc(4)); await read(1, 'ClientInit');
  const init = Buffer.alloc(24 + 4); init.writeUInt16BE(4, 0); init.writeUInt16BE(3, 2); Buffer.from([32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0]).copy(init, 4); init.writeUInt32BE(4, 20); init.write('Lock', 24);
  ws.send(init); assert.equal((await read(20, 'SetPixelFormat'))[0], 0);
  return read;
}
// The page's side, as noVNC does it.
async function watch(ws) {
  if (ws.readyState !== WebSocket.OPEN) await once(ws, 'open', { signal: AbortSignal.timeout(2000) });
  assert.equal(String(await ws.read(12, 'the relay\'s version')), 'RFB 003.008\n'); ws.send(Buffer.from('RFB 003.008\n'));
  assert.deepEqual([...await ws.read(2, 'security types')], [1, 1]); ws.send(Buffer.from([1])); assert.deepEqual([...await ws.read(4, 'the result')], [0, 0, 0, 0]);
  ws.send(Buffer.from([1])); const init = await ws.read(24, 'ServerInit'); await ws.read(init.readUInt32BE(20), 'the name'); return [init.readUInt16BE(0), init.readUInt16BE(2)];
}
async function opened(f) {
  const host = await f.host(), auth = await f.page(), grant = await f.connect(auth); assert.equal(grant.status, 200, JSON.stringify(grant.body));
  const page = f.screen(grant.body, auth), asked = await host.take('host.lock-console.open'), line = f.dial(asked.consoleId), read = await serve(line);
  assert.deepEqual(await watch(page), [4, 3]);
  return { host, auth, grant: grant.body, page, asked, line, read };
}

test('A PC offers its lock screen only while its Host can show it and says Windows is locked', async t => {
  const f = await fixture(t), offer = async () => (await f.listed()).consoleWebViewProtocol ?? null;
  assert.equal(await offer(), null, 'no Host');
  const host = await f.host({ said: null }); assert.equal(await offer(), null, 'a Host that has not said it can');
  host.say(hello({})); host.say(hello({ force: 'pc-power-force-v1' })); await host.tell(locked); assert.equal(await offer(), null, 'a Host from before it');
  host.say(hello({ lockConsole: 'lock-console-v2' })); await host.tell(locked); assert.equal(await offer(), null, 'another version of it');
  host.say(hello()); await host.tell(locked); const row = await f.listed();
  assert.equal(row.consoleWebViewProtocol, 'console-webview-v1');
  assert.equal('consoleBrowserProtocol' in row || 'consoleRelayProtocol' in row, false, 'what released clients read for a VM is not said of a PC');
  for (const [why, change, code] of [['unlocked', open, 'console_not_locked'], ['signed out', { ...locked, interactiveSession: false, consoleRecoveryReason: 'windows_login_required' }, 'console_signed_out'], ['no service', { ...locked, service: false }, 'console_host_unavailable']]) {
    await host.tell(change); assert.equal(await offer(), null, why); const auth = await f.page(), refused = await f.connect(auth);
    assert.deepEqual([refused.status, refused.body.error.code], [409, code], why);
  }
  await host.tell(locked); assert.equal(await offer(), 'console-webview-v1'); assert.equal(host.count('host.lock-console.open'), 0, 'nothing was asked of the Host');
  assert.equal(await f.listed('bobby'), undefined);
  assert.equal((await f.call(`/api/v1/desktops/${f.id}/console-webview`, { method: 'POST', data: {}, as: 'bobby' })).status, 404, 'an account it is not assigned to');
});

test('The lock screen goes both ways between the page and the Host, keys and pointer included, and no copied text; the unlock ends it with that word', async t => {
  const f = await fixture(t), { host, auth, grant, page, line, read, asked } = await opened(f);
  assert.equal(asked.consoleId, grant.id); assert.equal(grant.screen, 'host'); assert.deepEqual(grant.clipboardPolicy, { textToRemote: false, textToLocal: false }); assert.equal(grant.qemuConsolePreparation.status, 'unknown');
  const wants = Buffer.from([3, 0, 0, 0, 0, 0, 0, 4, 0, 3]); page.send(wants); assert.deepEqual(await read(10, 'the request'), wants);
  const picture = Buffer.concat([Buffer.from([0, 0, 0, 1, 0, 0, 0, 0, 0, 4, 0, 3, 0, 0, 0, 0]), randomBytes(48)]); line.send(picture); assert.deepEqual(await page.read(picture.length, 'the picture'), picture);
  const key = Buffer.from([4, 1, 0, 0, 0, 0, 0, 0x61]), pointer = Buffer.from([5, 1, 0, 2, 0, 1]);
  page.send(key); assert.deepEqual(await read(8, 'the key'), key); page.send(pointer); assert.deepEqual(await read(6, 'the press'), pointer);
  // While it is open the list keeps offering it, also as the Host says it is unlocked a moment before it closes; the desktop takes no stream meanwhile.
  await host.tell(open); assert.equal((await f.listed()).consoleWebViewProtocol, 'console-webview-v1');
  assert.equal(f.relay.console.blocked(f.id), true);
  line.close(1000, 'console_unlocked'); assert.equal((await page.over)[1], 'console_unlocked');
  await soon(() => !f.relay.console.blocked(f.id), 'the desktop to be free'); assert.equal((await f.listed()).consoleWebViewProtocol, undefined);
  assert.deepEqual(f.proxmoxAsked, []);
  const rows = f.audit(); assert.deepEqual(rows.map(row => row[0]).sort(), ['console_ended', 'console_granted', 'console_ready']);
  assert.ok(rows.every(([, subject]) => subject.screen === 'host' && subject.desktopId === f.id && !('qemu' in subject)));
  assert.equal(rows.find(row => row[0] === 'console_ended')[1].code, 'console_unlocked');
  assert.equal((await f.connect(auth)).body.error.code, 'console_not_locked', 'and it is not opened again');
});

test('Copied text sent by a page never reaches the lock screen', async t => {
  const f = await fixture(t), { page, line } = await opened(f), text = Buffer.concat([Buffer.from([6, 0, 0, 0, 0, 0, 0, 5]), Buffer.from('hello')]);
  let got = false; line.on('message', () => { got = true; }); page.send(text); await Promise.race([page.over, new Promise(resolve => setTimeout(resolve, 200))]); assert.equal(got, false);
});

test('What the Host says as it ends is told in fixed words; anything else is a connection that ended', async t => {
  for (const [said, told] of [['console_identity_changed', 'console_signed_out'], ['console_unavailable', 'console_host_unavailable'], ['console_protocol_error', 'console_protocol_error'], ['authorization_revoked', 'console_transport_closed'], ['', 'console_transport_closed']]) {
    const f = await fixture(t), { page, line } = await opened(f); line.close(1000, said); assert.equal((await page.over)[1], told, said);
  }
});

test('An end before the first picture is told as what it is too', async t => {
  for (const [said, told] of [['console_unlocked', 'console_unlocked'], ['console_identity_changed', 'console_signed_out'], ['console_unavailable', 'console_host_unavailable']]) {
    const f = await fixture(t), host = await f.host(), auth = await f.page(), grant = await f.connect(auth), page = f.screen(grant.body, auth), asked = await host.take('host.lock-console.open'), line = f.dial(asked.consoleId);
    await once(line, 'open'); line.close(1000, said); assert.equal((await page.over)[1], told, said); await soon(() => !f.relay.console.blocked(f.id), said);
  }
});

test('An update of the Host waits while its lock screen is looked at, and not longer', async t => {
  const f = await fixture(t), updates = f.relay.hostUpdate; await f.host(); assert.equal(updates.busy(f.id), false);
  const other = await fixture(t), { page } = await opened(other); assert.equal(other.relay.hostUpdate.busy(other.id), true); assert.equal(other.relay.hostUpdate.busy(other.id, true), false, 'an update of all at once ends it, as it ends a stream');
  page.close(); await soon(() => !other.relay.hostUpdate.busy(other.id), 'the update to be free');
});

test('While the Host is away for a reason the server knows, the page is told that one and may ask again; nothing is asked of the Host', async t => {
  const f = await fixture(t), host = await f.host(), auth = await f.page(), pc = f.relay.pcPower, asked = async () => { const { status, body } = await f.connect(auth); return [status, body.error?.code, body.error?.details?.reason ?? body.error?.reason, body.error?.details?.action ?? body.error?.action]; };
  f.relay.hostUpdate.operations.set(f.id, { id: 'u', desktopId: f.id, status: 'installing', submittedAt: Date.now(), checkedAt: Date.now() }); assert.deepEqual(await asked(), [409, 'console_busy', 'host_update', undefined]);
  f.relay.hostUpdate.operations.delete(f.id);
  for (const action of ['reboot', 'shutdown']) { const busy = pc.busy; pc.busy = id => id === f.id; pc.operations.set(f.id, { action, desktopId: f.id }); try { assert.deepEqual(await asked(), [409, 'console_busy', 'power', action]); } finally { pc.busy = busy; pc.operations.delete(f.id); } }
  f.relay.hosts.get(f.id).capabilitiesPending = true; assert.deepEqual(await asked(), [409, 'console_busy', 'host_starting', undefined], 'it has just come back');
  assert.equal(host.count('host.lock-console.open'), 0); await host.tell(locked); assert.equal((await f.connect(auth)).status, 200, 'and then it opens: none of the refusals counted');
});

test('A restart or a shutdown from the app ends it with that word', async t => {
  for (const [action, told] of [['reboot', 'console_vm_restarting'], ['shutdown', 'console_vm_unavailable']]) {
    const f = await fixture(t), { page, line } = await opened(f), pc = f.relay.pcPower; pc.busy = id => id === f.id; pc.operations.set(f.id, { action, desktopId: f.id });
    line.close(1000, 'console_identity_changed'); assert.equal((await page.over)[1], told); delete pc.busy; pc.operations.delete(f.id);
  }
});

test('An open lock screen counts as use of the desktop for an update, and another account\'s is not cut by an ordinary one', async t => {
  const f = await fixture(t); const { page } = await opened(f), updates = f.relay.hostUpdate, alice = f.store.findUser('alice').id;
  assert.equal(updates.view(f.id, null).sessionActive, true); assert.deepEqual([f.relay.lockConsoles.shown(f.id), f.relay.lockConsoles.shown(f.id, alice), f.relay.lockConsoles.shown(f.id, 'somebody')], [true, false, true]);
  f.store.replaceVmAssignments('bobby', [f.id], 'fixture');
  const cut = await f.call(`/api/v1/desktops/${f.id}/host-update`, { method: 'POST', data: { version: '9.9.9', disconnectSessions: true }, as: 'bobby' }); assert.deepEqual([cut.status, cut.body.error.code], [409, 'desktop_busy']);
  assert.notEqual((await f.call(`/api/v1/desktops/${f.id}/host-update`, { method: 'POST', data: { version: '9.9.9', disconnectSessions: true }, as: 'alice' })).body.error.code, 'desktop_busy', 'one\'s own is');
  page.close(); await soon(() => !updates.view(f.id, null).sessionActive, 'the desktop to be free');
});

test('The page closing, the assignment taken back and the Host going away each end the Host\'s connection', async t => {
  const ends = { page: f => f.page.close(), assignment: f => f.store.revoke('alice', f.id), host: f => f.host.terminate() };
  for (const [name, end] of Object.entries(ends)) {
    const f = await fixture(t), open = await opened(f); end({ ...f, ...open }); await Promise.race([open.line.over, new Promise((_, reject) => setTimeout(() => reject(Error(name + ': the line stays')), 2000))]);
    const [, reason] = await open.page.over; if (name !== 'page') assert.equal(reason, name === 'host' ? 'console_transport_closed' : 'authorization_revoked');
    await soon(() => !f.relay.console.blocked(f.id), name);
  }
});

test('A Host that refuses, answers late or not at all is told as what it is, and leaves nothing behind', async t => {
  for (const [name, act, told] of [['not locked any more', (host, id) => host.say({ type: 'host.lock-console.refused', consoleId: id, code: 'not_locked' }), 'console_not_locked'], ['its helper failed', (host, id) => host.say({ type: 'host.lock-console.refused', consoleId: id, code: 'helper_failed' }), 'console_host_unavailable'], ['Windows asks for Ctrl+Alt+Del', (host, id) => host.say({ type: 'host.lock-console.refused', consoleId: id, code: 'needs_sas' }), 'console_needs_sas'], ['silence', () => {}, 'console_host_unavailable']]) {
    const f = await fixture(t, { waitMs: 300 }), host = await f.host(), auth = await f.page(), grant = await f.connect(auth), page = f.screen(grant.body, auth), asked = await host.take('host.lock-console.open');
    act(host, asked.consoleId); assert.equal((await page.over)[1], told, name); assert.equal(f.relay.lockConsoles.waiting.size, 0); await soon(() => !f.relay.console.blocked(f.id), name);
    const late = f.dial(asked.consoleId); const [error] = await once(late, 'error'); assert.match(String(error), /401/, 'a connection after it is refused');
  }
});

test('Only the asked Host may bring the lock screen: another Host, a wrong token, an unknown number and a second connection are refused', async t => {
  const f = await fixture(t); await f.host({ name: 'other' }); const host = await f.host(), auth = await f.page(), grant = await f.connect(auth), page = f.screen(grant.body, auth), { consoleId } = await host.take('host.lock-console.open');
  const refused = async (id, token) => { const [error] = await once(f.dial(id, token), 'error'); return String(error); };
  assert.match(await refused(consoleId, f.pcs.other.token), /401/); assert.match(await refused(consoleId, newToken()), /401/); assert.match(await refused(randomUUID()), /401/);
  // Another Host cannot refuse it either.
  f.relay.hosts.get(f.pcs.other.id).ws; f.relay.lockConsoles.refused(f.relay.hosts.get(f.pcs.other.id), { consoleId, code: 'not_locked' }); assert.equal(f.relay.lockConsoles.waiting.size, 1);
  const line = f.dial(consoleId); await serve(line); assert.deepEqual(await watch(page), [4, 3]); assert.match(await refused(consoleId), /401/, 'one connection for one Console');
});

test('A native Console (released clients) stays a VM\'s', async t => {
  const f = await fixture(t); await f.host(); const user = f.store.findUser('alice');
  await assert.rejects(f.relay.console.create(user, tokenHash(f.tokens.alice), f.id), error => error.code === 'desktop_not_found');
});
