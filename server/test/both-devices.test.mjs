import test from 'node:test';
import assert from 'node:assert/strict';
import { once } from 'node:events';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { hashPassword, tokenHash } from '../src/security.mjs';
import { totpAt } from '../src/mfa-primitives.mjs';
import { fixture as twoStep, password as twoStepPassword } from './helpers/mfa-management-fixture.mjs';

// both-devices-v1 (client-session-policy.mjs, session-access.mjs): one PC and one phone of an account are signed in side by
// side, each can sign the other out, and two of a kind are asked about as ever. Only for an app that says it has that
// button; one that does not takes the place of every sign-in of the account, as all did before.
const origin = 'https://both-devices.fixture.invalid', password = 'Only-a-synthetic-two-device-fixture-5!';
const minute = 60000, askedFor = 'session_reauthentication_required', taken = 'pc_login_requires_interaction';
const machineUuid = '12345678-1234-1234-1234-123456789abc';
const pc = { platform: 'windows', beside: 'v1' }, phone = { platform: 'android', beside: 'v1' };
const oldPc = { platform: 'windows' }, oldPhone = { platform: 'android' };
let passwordHash;

async function fixture(t, { stream = false, look = {} } = {}) {
  passwordHash ??= await hashPassword(password);
  const store = new Store(':memory:'), vault = new Vault(Buffer.alloc(32, 31)), sockets = []; let clock = Date.now(), mono = 1000, server, base;
  const owner = store.addUser({ name: 'owner', passwordHash, role: 'admin' });
  for (const name of ['alice', 'bobby']) store.addUser({ name, passwordHash });
  store.syncProxmox([170, 171].map(vmid => ({ vmid, node: 'pve', name: `VM ${vmid}`, status: 'running' })), 'fixture');
  store.assign('alice', 'pve-170'); store.assign('alice', 'pve-171');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve-fixture.example', tokenId: 'fixture@pve!broker', secret: 'only-fixture-secret' }), owner);
  async function start() {
    server = await buildServer({ store, vault, publicOrigin: origin, loginLimit: 60, addressLimit: 90, proxmox: { machineIdentity: async () => ({ machineUuid }) },
      sessionAccessOptions: { now: () => clock, monotonic: () => mono }, desktopEventOptions: { tickMs: 20, authorizationMs: 20, ...look }, relayOptions: { authorizationMs: 20 },
      logger: { error: error => assert.fail(error) } });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); base = 'http://127.0.0.1:' + server.address().port;
  }
  const stop = async () => { for (const ws of sockets.splice(0)) ws.terminate(); server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); };
  await start(); t.after(async () => { await stop(); store.close(); });
  const named = (device, intent) => ({ ...(intent ? { 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': intent } : {}),
    ...(device?.platform ? { 'X-Multitap-Client-Platform': device.platform } : {}), ...(device?.beside ? { 'X-Multitap-Both-Devices': device.beside } : {}) });
  const call = async (path, { data, token, headers = {}, method } = {}) => {
    const response = await fetch(base + '/api/v1' + path, { method: method ?? (data === undefined ? 'GET' : 'POST'), headers: { Origin: origin,
      ...(data === undefined ? {} : { 'Content-Type': 'application/json' }), ...(token ? { Authorization: 'Bearer ' + token } : {}), ...headers }, body: data === undefined ? undefined : JSON.stringify(data) });
    const body = await response.json(); return { status: response.status, code: body.error?.code ?? null, token: body.sessionToken, body, policy: response.headers.get('x-multitap-session-policy') };
  };
  const signIn = (device, intent = 'confirmable-v1', { username = 'alice', extra = {} } = {}) => call('/auth/login', { data: { username, password }, headers: { ...named(device, intent), ...extra } });
  async function socket(path, token, headers = {}) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + path, { headers: { Origin: origin, Authorization: 'Bearer ' + token, ...headers }, perMessageDeflate: false });
    sockets.push(ws); ws.told = []; ws.on('message', (data, binary) => { if (!binary) ws.told.push(JSON.parse(String(data))); });
    ws.ended = once(ws, 'close').then(([code, reason]) => ({ code, reason: String(reason) }));
    await once(ws, 'open'); return ws;
  }
  const until = async (what, check) => { for (const end = Date.now() + 5000; Date.now() < end; await new Promise(resolve => setTimeout(resolve, 5))) if (check()) return; assert.fail(what); };
  const f = { store, call, signIn, socket, until, named, relay: () => server.relay,
    // The question for this device: the sign-ins it names, and its answer.
    async asked(device) {
      const answer = await signIn(device, 'confirmable-v1', { extra: { 'X-Multitap-Login-Context': 'v1' } }); assert.equal(answer.code, 'login_confirmation_required');
      const { challengeToken, existingLogin } = answer.body.error.details;
      return { sessions: existingLogin.sessionCount, yes: () => call('/auth/login/confirm', { data: { challengeToken, confirm: true }, headers: named(device, 'confirmable-v1') }) };
    },
    // Signed in without a question.
    async straight(device, username) { const answer = await signIn(device, 'confirmable-v1', { username }); assert.equal(answer.status, 200, JSON.stringify(answer.body)); assert.equal(answer.policy, 'windows-pc-v1'); return answer.token; },
    automatic: device => signIn(device, 'recovery-v1'),
    signOut: async token => assert.equal((await call('/auth/logout', { data: {}, token })).status, 200),
    others: token => call('/auth/logout/others', { data: {}, token }),
    // Why this sign-in is over; null while it is not.
    over: async token => (await call('/auth/me', { token })).code,
    events: () => store.db.prepare('SELECT event,subject FROM audit_events WHERE actor=? ORDER BY id').all(store.findUser('alice').id).map(row => row.event + (row.subject ? ' ' + row.subject : '')),
    watch: (token, live = 'devices') => socket('/api/v1/events', token, live ? { 'x-totb-live': live } : {}),
    // What the app's line shows after these answers of the channel.
    shown: ws => ws.told.filter(value => value.type === 'devices').at(-1)?.others,
    advance: ms => { clock += ms; mono += ms; }, restart: async () => { await stop(); await start(); } };
  if (stream) {
    const adminLogin = await fetch(base + '/api/v1/admin/login', { method: 'POST', headers: { 'Content-Type': 'application/json', Origin: origin }, body: JSON.stringify({ username: 'owner', password }) });
    f.adminCookie = adminLogin.headers.get('set-cookie').split(';')[0]; const csrf = (await adminLogin.json()).csrfToken;
    const made = await call('/admin/desktops/pve-170/enrollment', { data: {}, headers: { Cookie: f.adminCookie, 'X-CSRF-Token': csrf } });
    const enrolled = await call('/hosts/enroll', { data: { code: made.body.code, hostname: 'Fixture VM', machineUuid, version: '0.1.0' } }); assert.equal(enrolled.status, 201);
    const host = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + enrolled.body.hostToken }, perMessageDeflate: false });
    sockets.push(host); host.told = []; host.on('message', (data, binary) => { if (!binary) host.told.push(JSON.parse(String(data))); }); await once(host, 'open'); f.host = host;
    f.stream = async token => {
      const connection = await call('/desktops/pve-170/connect', { method: 'POST', token }); assert.equal(connection.status, 200, JSON.stringify(connection.body));
      const ws = await socket('/api/v1/sessions/' + connection.body.sessionId, token); await until('the Host starts it', () => host.told.some(value => value.type === 'session.start' && value.sessionId === connection.body.sessionId));
      return { ws, id: connection.body.sessionId };
    };
  }
  return f;
}

test('a PC and a phone are signed in side by side, and each one is told about the other', async t => {
  const f = await fixture(t), desk = await f.straight(pc), deskLine = await f.watch(desk);
  await f.until('the PC is alone', () => f.shown(deskLine)?.length === 0);
  const pocket = await f.straight(phone), pocketLine = await f.watch(pocket);
  assert.equal(await f.over(desk), null); assert.equal(await f.over(pocket), null);
  await f.until('the phone reads of the PC', () => f.shown(pocketLine)?.join() === 'pc'); await f.until('and the PC of the phone', () => f.shown(deskLine)?.join() === 'phone');
  // Its own channel only says that much: the kind of device, nothing of a token or an address.
  assert.deepEqual(Object.keys(pocketLine.told.find(value => value.type === 'devices')).sort(), ['others', 'revision', 'type']);
  await f.signOut(desk); await f.until('the PC has gone', () => f.shown(pocketLine)?.length === 0);
  // An app that does not ask for it, a released one, hears nothing of it: it would drop a channel that says more than it knows.
  const plain = await f.straight(pc), plainLine = await f.watch(plain, 'resources,catalog,notices'); await f.until('ready', () => plainLine.told.some(value => value.type === 'desktops.ready'));
  await f.until('the phone reads of it', () => f.shown(pocketLine)?.join() === 'pc'); await new Promise(resolve => setTimeout(resolve, 80));
  assert.equal(plainLine.told.some(value => value.type === 'devices'), false);
  // Once for each change, not with every look the server takes.
  assert.deepEqual(pocketLine.told.filter(value => value.type === 'devices').map(value => [value.revision, value.others.join()]), [[1, 'pc'], [2, ''], [3, 'pc']]);
});

for (const [name, kind, other] of [['PC', pc, phone], ['phone', phone, pc]]) test(`a second ${name} is asked about the first one alone, and leaves the other device be`, async t => {
  const f = await fixture(t), first = await f.straight(kind), beside = await f.straight(other), line = await f.watch(beside);
  assert.equal((await f.automatic(kind)).code, taken, 'by itself it takes nobody\'s place');
  const question = await f.asked(kind); assert.equal(question.sessions, 1); assert.equal(await f.over(first), null);
  const next = await question.yes(); assert.equal(next.status, 200); assert.equal(next.policy, 'windows-pc-v1');
  assert.equal(await f.over(first), 'pc_login_replaced'); assert.equal(await f.over(beside), null); assert.equal(await f.over(next.token), null);
  assert.equal(line.readyState, WebSocket.OPEN); assert.equal((await f.automatic(kind)).code, taken);
});

test('the other device coming, going or being replaced meanwhile does not spoil an answer that is not about it', async t => {
  const f = await fixture(t), first = await f.straight(pc), question = await f.asked(pc);
  const pocket = await f.straight(phone), next = await question.yes(); assert.equal(next.status, 200);
  assert.equal(await f.over(first), 'pc_login_replaced'); assert.equal(await f.over(pocket), null);
  // One of its own kind does.
  const again = await f.asked(pc), third = await f.asked(pc); assert.equal((await third.yes()).status, 200); assert.equal((await again.yes()).code, 'login_confirmation_changed');
  assert.equal(await f.over(pocket), null);
});

test('one device signs the other out: its windows and streams end at once, its app does not come back by itself, and nobody else is touched', async t => {
  const f = await fixture(t, { stream: true }), desk = await f.straight(pc), pocket = await f.straight(phone), bobby = await f.straight(pc, 'bobby');
  const deskLine = await f.watch(desk), pocketLine = await f.watch(pocket), stream = await f.stream(desk);
  await f.until('the phone reads of the PC', () => f.shown(pocketLine)?.join() === 'pc');
  assert.deepEqual((await f.others(pocket)).body, { ended: 1 });
  assert.deepEqual(await deskLine.ended, { code: 1008, reason: 'pc_login_replaced' }); assert.equal((await stream.ws.ended).reason, 'pc_login_replaced');
  await f.until('the Host puts its displays back', () => f.host.told.some(value => value.type === 'session.stop' && value.sessionId === stream.id)); assert.equal(f.relay().sessions.size, 0);
  assert.equal(await f.over(desk), 'pc_login_replaced'); assert.equal((await f.call('/desktops', { token: desk })).code, 'pc_login_replaced');
  await f.until('and that it has gone', () => f.shown(pocketLine)?.length === 0); assert.equal(pocketLine.readyState, WebSocket.OPEN);
  assert.equal(await f.over(pocket), null); assert.equal(await f.over(bobby), null);
  assert.equal(f.store.db.prepare("SELECT count(*) n FROM sessions WHERE purpose='admin'").get().n, 1, 'an administrator page is no device of the apps');
  assert.equal(f.events().filter(event => event.startsWith('client_logout_others')).join(), 'client_logout_others 1');
  // The remembered password would sign the PC in again a moment later; a person can.
  assert.equal((await f.automatic(pc)).code, askedFor); const back = await f.straight(pc); assert.equal(await f.over(pocket), null);
  assert.deepEqual((await f.others(back)).body, { ended: 1 }); assert.equal(await f.over(pocket), 'pc_login_replaced'); assert.equal((await f.automatic(phone)).code, askedFor);
  // Nothing left to end is no failure, and leaves no trace in the records.
  assert.deepEqual((await f.others(back)).body, { ended: 0 }); assert.equal(f.events().filter(event => event.startsWith('client_logout_others')).length, 2);
});

test('the other device that is signed in again before the server looks again is told of again', async t => {
  // A look waits for Proxmox, seconds long at times. The app takes its line away by itself after the button, and the look that
  // comes to its end after that finds what was there before: the server says it all the same, or the line would stay away.
  let looks = 0, waits = Promise.resolve(), go; const f = await fixture(t, { look: { refresh: () => { ++looks; return waits; } } });
  const desk = await f.straight(pc), pocket = await f.straight(phone), pocketLine = await f.watch(pocket), said = () => pocketLine.told.filter(value => value.type === 'devices').map(value => value.others.join());
  await f.until('the phone reads of the PC', () => said().join('/') === 'pc');
  waits = new Promise(resolve => { go = resolve; }); const before = looks; await f.until('a look waits', () => looks > before);
  assert.deepEqual((await f.others(pocket)).body, { ended: 1 }); const again = await f.straight(pc); assert.equal(await f.over(desk), 'pc_login_replaced'); assert.equal(await f.over(again), null);
  go(); await f.until('and reads of it again', () => said().join('/') === 'pc/pc');
});

test('only somebody signed in signs others out, and says nothing with it', async t => {
  const f = await fixture(t), desk = await f.straight(pc), pocket = await f.straight(phone); await f.signOut(pocket);
  assert.equal((await f.others(pocket)).status, 401); assert.equal((await f.call('/auth/logout/others', { data: {} })).status, 401);
  assert.equal((await f.call('/auth/logout/others', { data: { device: 'pc' }, token: desk })).code, 'unexpected_field');
  f.advance(31 * minute); assert.equal((await f.others(desk)).code, 'session_idle_timeout');
});

test('a PC that was left alone is signed out by itself, and that is no matter of the phone', async t => {
  const f = await fixture(t), desk = await f.straight(pc); f.advance(20 * minute);
  const pocket = await f.straight(phone); f.advance(11 * minute);
  assert.equal(await f.over(desk), 'session_idle_timeout'); assert.equal(await f.over(pocket), null);
  await f.signOut(pocket); const again = await f.automatic(phone); assert.equal(again.status, 200, 'the phone\'s own last sign-in was signed out by hand');
  assert.equal((await f.automatic(pc)).code, askedFor);
  f.advance(31 * minute); assert.equal(await f.over(again.token), 'session_idle_timeout'); assert.equal((await f.automatic(phone)).code, askedFor);
  await f.signOut(await f.straight(pc)); assert.equal((await f.automatic(pc)).status, 200); assert.equal((await f.automatic(phone)).code, askedFor);
});

test('an app without the button takes the place of every sign-in of the account after its question, as before', async t => {
  const f = await fixture(t), desk = await f.straight(pc), pocket = await f.straight(phone);
  assert.equal((await f.automatic(oldPhone)).code, taken); const question = await f.asked(oldPhone); assert.equal(question.sessions, 2);
  const old = await question.yes(); assert.equal(old.status, 200); assert.equal(await f.over(desk), 'pc_login_replaced'); assert.equal(await f.over(pocket), 'pc_login_replaced');
  // One that has it comes in beside such a phone, which is known for one all the same.
  const next = await f.straight(pc); assert.equal(await f.over(old.token), null); assert.equal((await f.asked(oldPc)).sessions, 2);
  await f.signOut(next); await f.signOut(old.token);
  // What an app that says nothing reads out of the last sign-in is the last one of all, whichever device it was.
  const left = await f.straight(oldPc); f.advance(31 * minute); assert.equal(await f.over(left), 'session_idle_timeout'); assert.equal((await f.automatic(oldPhone)).code, askedFor);
  assert.equal((await f.automatic(phone)).status, 200);
});

test('the button is said once and exactly, and by an app that names its policy', async t => {
  const f = await fixture(t), desk = await f.straight(pc);
  for (const extra of [{ beside: 'V1' }, { beside: 'v1, v1' }, { beside: 'true' }]) assert.equal((await f.asked({ ...phone, ...extra })).sessions, 1);
  const bare = await f.call('/auth/login', { data: { username: 'alice', password }, headers: f.named(phone) }); assert.equal(bare.code, 'login_confirmation_required', 'without the policy headers it is an app from before them');
  assert.equal(await f.over(desk), null);
});

test('a phone that updates itself goes on from its own sign-in while a PC is signed in', async t => {
  const f = await fixture(t), desk = await f.straight(pc), pocket = await f.straight(phone);
  const { code } = (await f.call('/auth/update-code', { data: {}, token: pocket })).body;
  assert.equal((await f.automatic(phone)).code, taken);
  const back = await f.signIn(phone, 'recovery-v1', { extra: { 'X-Multitap-Update-Code': code } }); assert.equal(back.status, 200);
  assert.equal(await f.over(desk), null); assert.equal(await f.over(back.token), null); assert.equal(await f.over(pocket), 'session_expired');
  assert.equal(f.store.db.prepare("SELECT count(*) n FROM sessions WHERE purpose='client'").get().n, 2);
});

test('the phone that is signed in while the server is updated stays a phone', async t => {
  const f = await fixture(t), pocket = await f.straight(phone), hash = tokenHash(pocket);
  assert.equal(f.store.db.prepare('SELECT issuer FROM sessions WHERE token_hash=?').get(hash).issuer, 'legacy');
  // As the version before 1.2.122 stored it: a PC's sign-in, with the phone's name in the history.
  f.store.db.prepare("UPDATE sessions SET issuer='windows-pc-v1' WHERE token_hash=?").run(hash); assert.equal((await f.asked(pc)).sessions, 1);
  await f.restart(); const desk = await f.straight(pc); assert.equal(await f.over(pocket), null); assert.equal(await f.over(desk), null);
  // And a PC's stays a PC's.
  await f.restart(); assert.equal(f.store.db.prepare('SELECT issuer FROM sessions WHERE token_hash=?').get(tokenHash(desk)).issuer, 'windows-pc-v1'); assert.equal((await f.asked(pc)).sessions, 1);
});

test('a desktop moves from one device to the other with one question, and the sign-ins stay', async t => {
  const f = await fixture(t, { stream: true }), desk = await f.straight(pc), pocket = await f.straight(phone), stream = await f.stream(desk);
  const listed = (await f.call('/desktops', { token: pocket })).body.desktops.find(desktop => desktop.id === 'pve-170'); assert.deepEqual(listed.activeSession, { mine: true });
  // The administrator's list of who is signed in keeps the two apart: the desktop is open on the PC, not on the phone.
  const { logins } = (await f.call('/admin/notices', { headers: { Cookie: f.adminCookie } })).body.audience;
  assert.deepEqual(logins.map(row => [row.account, row.platform, row.connections, row.desktops]).sort((a, b) => a[1].localeCompare(b[1])), [['alice', 'android', 0, []], ['alice', 'windows', 1, ['VM 170']]]);
  const busy = await f.call('/desktops/pve-170/connect', { method: 'POST', token: pocket, headers: { 'X-Multitap-Takeover-Context': 'v1' } }); assert.equal(busy.code, 'desktop_busy');
  assert.equal(stream.ws.readyState, WebSocket.OPEN, 'asking ends nothing');
  assert.equal((await f.call('/desktops/pve-170/takeover', { token: pocket, data: { context: busy.body.error.details.takeoverOffer.context }, headers: { 'X-Multitap-Takeover-Context': 'v1' } })).status, 200);
  await stream.ws.ended; const ended = stream.ws.told.find(value => value.type === 'session.ended'); assert.deepEqual([ended.reason, ended.detail], ['taken_over', 'same_account']);
  assert.equal(await f.over(desk), null); assert.equal(await f.over(pocket), null);
});

test('administrator pages leave room for a PC and a phone, however many there are, and none of the three ends another', async t => {
  const f = await fixture(t), page = async () => assert.equal((await f.call('/admin/login', { data: { username: 'owner', password } })).status, 200);
  const pages = () => f.store.db.prepare("SELECT token_hash FROM sessions WHERE purpose='admin' ORDER BY rowid").all().map(row => row.token_hash);
  for (let n = 0; n < 6; n++) await page(); const first = pages(); assert.equal(first.length, 4);
  const desk = await f.straight(pc, 'owner'), pocket = await f.straight(phone, 'owner'); assert.deepEqual(pages(), first, 'an app that signs in ends no page');
  await page(); const next = pages(); assert.equal(next.length, 4); assert.deepEqual(next.slice(0, 3), first.slice(1), 'the oldest page makes room for the new one');
  assert.equal(await f.over(desk), null); assert.equal(await f.over(pocket), null);
});

test('two-step sign-in keeps to the device that began it', async t => {
  const f = await twoStep(t), { secret } = await f.enroll(), step = () => totpAt(secret, Math.floor(f.now() / 30000));
  const named = { 'X-Multitap-Auth-Protocol': 'mfa-v1', 'X-Multitap-Session-Policy': 'windows-pc-v1', 'X-Multitap-Login-Intent': 'confirmable-v1', 'X-Multitap-Both-Devices': 'v1' };
  const signIn = async (first, second = first) => {
    f.next(); const asked = await f.call('/api/v1/auth/login', { data: { username: 'alice', password: twoStepPassword }, extra: { ...named, 'X-Multitap-Client-Platform': first } }); assert.equal(asked.status, 202);
    return f.call('/api/v1/auth/mfa/verify', { data: { challengeToken: asked.body.mfa.challengeToken, code: step() }, extra: { ...named, 'X-Multitap-Client-Platform': second } });
  };
  const desk = await signIn('windows'), pocket = await signIn('android'); assert.equal(desk.status, 200); assert.equal(pocket.status, 200);
  for (const { body } of [desk, pocket]) assert.equal((await f.call('/api/v1/auth/me', { token: body.sessionToken })).status, 200);
  // What the second step says about the device changes nothing: this is the phone that gave the password.
  const mixed = await signIn('android', 'windows'); assert.equal(mixed.body.error.code, 'login_confirmation_required');
  assert.equal((await f.call('/api/v1/auth/login/confirm', { data: { challengeToken: mixed.body.error.details.challengeToken, confirm: true }, extra: named })).status, 200);
  assert.equal((await f.call('/api/v1/auth/me', { token: desk.body.sessionToken })).status, 200); assert.equal((await f.call('/api/v1/auth/me', { token: pocket.body.sessionToken })).status, 401);
});
