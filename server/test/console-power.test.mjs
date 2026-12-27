// The power buttons beside an open Console, the whole way: the real server over loopback HTTP and WebSocket, the real
// PowerControl and an in-memory Proxmox with one VM. Its QEMU ends with a shutdown, a stop and in the middle of a restart
// (Proxmox restarts by a shutdown and a start) and takes the connection to the VM's screen along. No guest, device or network.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer, request } from 'node:http';
import { EventEmitter, once } from 'node:events';
import { randomBytes } from 'node:crypto';
import WebSocket from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { HttpError } from '../src/errors.mjs';
import { qemuConsoleProtocol } from '../src/qemu-console-preparation.mjs';
import { hashPassword, newToken, tokenHash } from '../src/security.mjs';
import { normalizeServerAccess } from '../update/server-access-policy.mjs';

const origin = 'https://console-power.invalid', password = 'Synthetic-console-power-only-42!', id = 'pve-149';
const machine = '12345678-1234-1234-1234-000000000149';
async function until(predicate, what) { for (let i = 0; i < 200; ++i) { if (predicate()) return; await new Promise(resolve => setTimeout(resolve, 5)); } assert.fail('did not come: ' + what); }

// The Host's channel. It answers a preparation at once, unless told not to.
class HostWire extends EventEmitter {
  readyState = 1; sent = []; prepares = true;
  send(bytes, _options, done) {
    const value = JSON.parse(String(bytes)); this.sent.push(value); done?.();
    if (value.type === 'host.qemu-console.prepare' && this.prepares) queueMicrotask(() => this.answer({ ok: true, reason: 'qemu_console_active' }));
  }
  // The answer to the last qemu-console message of the server.
  answer(extra) {
    const { operationId, nonce } = this.sent.findLast(value => value.type.startsWith('host.qemu-console.'));
    this.packet({ type: 'host.qemu-console.result', protocol: qemuConsoleProtocol, operationId, nonce, ok: false, attempted: false, workerQuiescent: true, ...extra });
  }
  asked(kind) { return this.sent.filter(value => value.type === 'host.qemu-console.' + kind); }
  // The answer to a renewal that has none yet: the display stays as it is.
  hold() {
    const ask = this.asked('renew').at(-1); if (!ask || ask.answered) return; ask.answered = true;
    this.packet({ type: 'host.qemu-console.held', protocol: qemuConsoleProtocol, operationId: ask.operationId, nonce: ask.nonce, sequence: ask.sequence, leaseMs: 30000 });
  }
  packet(value) { this.emit('message', Buffer.from(JSON.stringify(value)), false); }
  terminate() { if (this.readyState === 3) return; this.readyState = 3; this.emit('close'); }
  close() { this.terminate(); }
  ping() {}
}
// The VM's screen (VNC through Proxmox).
class Screen extends EventEmitter {
  readyState = 1; sent = [];
  send(bytes, _options, done) { this.sent.push(Buffer.from(bytes)); done?.(); }
  terminate() { if (this.readyState === 3) return; this.readyState = 3; this.emit('close', 1006); }
  close() { this.terminate(); }
  pause() {} resume() {} ping() {}
}
function virtualMachine() {
  const vm = { running: true, screens: [], submitted: [], task: { status: 'running', exitStatus: null }, silent: false,
    // QEMU ends: the VM is off and the connections to its screen are gone.
    turnOff() { vm.running = false; for (const screen of vm.screens) screen.terminate(); } };
  const state = () => vm.running ? 'running' : 'stopped';
  const proxmox = {
    async inventory(_config, { targets }) { return targets.map(target => ({ ...target, name: 'Memory VM', status: state() })); },
    async vmStatus() { return { status: state(), paused: false, uptimeSeconds: 100, diskWriteBytes: 1 }; },
    async power(_config, vmid, action, { beforeSubmit } = {}) { beforeSubmit?.(); vm.submitted.push(action); vm.task = { status: 'running', exitStatus: null }; return { node: 'fixture', task: `UPID:fixture:1:2:3:qm${action}:${vmid}:fixture@pve:` }; },
    async task() { return vm.task; },
    async consoleSnapshot(_config, vmid, { signal } = {}) {
      if (vm.silent) return new Promise((_resolve, reject) => signal.addEventListener('abort', () => reject(new HttpError(502, 'proxmox_unreachable')), { once: true }));
      if (!vm.running) throw new HttpError(409, 'console_vm_unavailable');
      return { node: 'fixture', vmid, machineUuid: machine, model: 'std' };
    },
    async openConsole() { const socket = new Screen(); vm.screens.push(socket); return { socket, password: 'PRIVATE_VNC_SECRET' }; },
  };
  return { vm, proxmox };
}
async function fixture(t, { attach = true, whyMs = 3000 } = {}) {
  const reservation = createServer(); await new Promise(resolve => reservation.listen(0, '127.0.0.1', resolve));
  const port = reservation.address().port; await new Promise(resolve => reservation.close(resolve));
  const access = normalizeServerAccess({ protocol: 'server-access-v1', primaryOrigin: origin, https: { enabled: true, origin, mode: 'proxy', listenHost: '127.0.0.1', listenPort: port },
    http: { enabled: false, origin: null, listenHost: '127.0.0.1', listenPort: port }, trustedProxies: ['127.0.0.1'] });
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), clock = { time: Date.now() }, now = () => clock.time;
  store.addUser({ name: 'alice', passwordHash: await hashPassword(password) });
  store.syncProxmox([{ vmid: 149, node: 'fixture', name: 'Memory VM', status: 'running', machineUuid: machine }], 'fixture');
  store.assign('alice', id);
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'PRIVATE_PVE_SECRET' }), 'fixture');
  const enrollment = newToken(), secret = tokenHash(newToken()); store.issueEnrollment(id, machine, tokenHash(enrollment), 'fixture');
  store.consumeEnrollment(tokenHash(enrollment), machine, { hostname: 'MemoryHost', version: '9.0.0', tokenHash: secret });
  const { vm, proxmox } = virtualMachine();
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, accessConfig: access, trustedProxies: access.trustedProxies, initialSetupOptions: { announce: () => {} },
    // The power is polled by the test alone; the clock of power, Console and hold is the test's.
    powerOptions: { now }, vmStateOptions: { now, sleep: () => new Promise(() => {}) }, sessionAccessOptions: { now },
    relayOptions: { authorizationMs: 3600000, heartbeatMs: 3600000, consoleOptions: { now, whyMs }, qemuConsoleOptions: { now } }, logger: { error: event => assert.fail(JSON.stringify(event)) } });
  await new Promise(resolve => server.listen(port, '127.0.0.1', resolve));
  t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const relay = server.relay;
  function call(path, { method = 'GET', data, headers = {} } = {}) {
    return new Promise((resolve, reject) => {
      const bytes = data === undefined ? null : Buffer.from(JSON.stringify(data));
      const req = request({ hostname: '127.0.0.1', port, path, method, headers: { Host: new URL(origin).host, 'X-Forwarded-Proto': 'https', ...(bytes ? { 'Content-Type': 'application/json', 'Content-Length': bytes.length } : {}), ...headers } }, res => {
        const chunks = []; res.on('data', value => chunks.push(value));
        res.on('end', () => { const text = Buffer.concat(chunks).toString(); resolve({ status: res.statusCode, headers: res.headers, body: text ? JSON.parse(text) : null }); });
      });
      req.on('error', reject); req.end(bytes);
    });
  }
  const signin = await call('/console/api/login', { method: 'POST', data: { username: 'alice', password }, headers: { Origin: origin } }); assert.equal(signin.status, 200);
  const page = { Origin: origin, Cookie: signin.headers['set-cookie'][0].split(';')[0], 'X-Multitap-Console-CSRF': signin.body.csrfToken };
  const token = newToken(); store.createSession(store.findUser('alice'), tokenHash(token), now(), 8 * 3600000, 'client');
  const app = { Authorization: 'Bearer ' + token };
  const f = { store, relay, vm, clock, host: null,
    attachHost(extra = {}) {
      const wire = new HostWire(); relay.attachHost(wire, store.authenticateHost(secret), secret, true); f.host = wire;
      wire.report = more => wire.packet({ type: 'host.capabilities', capabilities: { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, qemuConsoleProtocol, ...more } });
      wire.report(extra); return wire;
    },
    connect: () => call(`/console/api/desktops/${id}/connect`, { method: 'POST', data: {}, headers: page }),
    proof: async console => (await call(`/console/api/desktops/${id}/sessions/${console.id}`, { headers: page })).body.qemuConsolePreparation.status,
    power: action => call(`/api/v1/desktops/${id}/power`, { method: 'POST', data: { action }, headers: app }),
    // What an app sees of the desktop; it follows its power task with the second.
    row: async () => (await call('/api/v1/desktops', { headers: app })).body.desktops[0],
    follow: async () => { clock.time += 2500; return (await call(`/api/v1/desktops/${id}/power`, { headers: app })).body; },
    // A Console as a person has it open: the page's socket, and the VM's screen behind it.
    async open() {
      const reply = await f.connect(); assert.equal(reply.status, 200, JSON.stringify(reply.body));
      const before = vm.screens.length, socket = new WebSocket(`ws://127.0.0.1:${port}${reply.body.wsPath}`, { headers: { Host: new URL(origin).host, 'X-Forwarded-Proto': 'https', Origin: origin, Cookie: page.Cookie } });
      const closed = once(socket, 'close').then(([code, reason]) => ({ code, reason: String(reason) }));
      await once(socket, 'open'); await until(() => vm.screens.length > before, 'the VM\'s screen');
      const format = Buffer.alloc(24); format.writeUInt16BE(4, 0); format.writeUInt16BE(3, 2); Buffer.from([32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 16, 8, 0, 0, 0, 0]).copy(format, 4);
      vm.screens.at(-1).emit('message', Buffer.concat([Buffer.from('RFB 003.008\n'), Buffer.from([1, 1]), Buffer.alloc(4), format]), true);
      socket.send(Buffer.concat([Buffer.from('RFB 003.008\n'), Buffer.from([1, 1])]));
      const value = relay.console.grants.get(reply.body.id); await until(() => value.state === 'active', 'an open Console');
      return { id: reply.body.id, socket, closed, value, screen: vm.screens.at(-1), prepared: reply.body.qemuConsolePreparation.status };
    } };
  if (attach) f.attachHost();
  return f;
}

test('다시 시작 beside an open Console is taken; the Console goes on through it as far as QEMU does, says that the desktop restarts, and opens again when it is on', async t => {
  const f = await fixture(t), open = await f.open(); assert.equal(open.prepared, 'isolated');
  const before = await f.row(); assert.equal(before.consoleInUse, true);
  assert.equal(before.display.changing, null, 'the apps grey their power buttons while this says something');
  // What the apps before that word know stays as it was: the display is taken, and its number of monitors out of reach.
  assert.equal(before.display.busy, true); assert.equal(before.display.stale, true);
  const taken = await f.power('reboot'); assert.equal(taken.status, 202, JSON.stringify(taken.body)); assert.deepEqual(f.vm.submitted, ['reboot']);
  // Windows is on its way out: the server's looks at the open Console, a renewal the Host answers without its session, then the Host's end.
  f.relay.revalidate(); assert.equal(open.value.closed, false, 'the restart does not cut the picture');
  f.clock.time += 10000; f.relay.revalidate(); assert.equal(f.host.asked('renew').length, 1);
  f.host.answer({ reason: 'qemu_console_identity_changed' }); assert.equal(open.value.closed, false); assert.equal(await f.proof(open), 'unknown');
  f.host.report(); assert.equal(f.host.asked('prepare').length, 1, 'nothing is asked of a Windows on its way out');
  f.relay.dropHost(f.relay.hosts.get(id), 'host_disconnected'); f.relay.revalidate(); assert.equal(open.value.closed, false);
  // Windows is down, and QEMU with it.
  f.vm.turnOff(); assert.deepEqual(await open.closed, { code: 1008, reason: 'console_vm_restarting' });
  const refused = { code: 'console_busy', details: { reason: 'power', action: 'reboot' } };
  const why = async () => { const reply = await f.connect(); assert.equal(reply.status, 409); return { code: reply.body.error.code, details: reply.body.error.details }; };
  assert.deepEqual(await why(), refused);
  // Proxmox ends the task here and starts the VM a moment later. The page asks on, also more often than the six Consoles a minute.
  f.vm.task = { status: 'stopped', exitStatus: 'OK' }; assert.equal((await f.follow()).powerTask.status, 'stopped');
  for (let n = 0; n < 8; n++) assert.deepEqual(await why(), refused);
  f.vm.running = true; const again = await f.open(); assert.equal(again.prepared, 'unknown', 'Windows is starting: no Host yet');
  // Windows is up. The Host first reports its sign-in screen, then the session, and gets the display ready for this Console too.
  const back = f.attachHost({ interactiveSession: false, streaming: false, virtualDisplayReady: false }); assert.equal(back.asked('prepare').length, 0);
  back.report(); assert.equal(back.asked('prepare').length, 1); await until(() => again.value.qemuOperation?.status === 'held', 'the hold');
  assert.equal(await f.proof(again), 'isolated'); assert.equal(again.socket.readyState, WebSocket.OPEN);
});

for (const action of ['stop', 'shutdown']) test(`${action} beside an open Console ends it with the word that the desktop is off, and 켜기 is free at once`, async t => {
  const f = await fixture(t), open = await f.open();
  assert.equal((await f.power(action)).status, 202); f.relay.revalidate(); assert.equal(open.value.closed, false);
  f.vm.turnOff(); assert.deepEqual(await open.closed, { code: 1008, reason: 'console_vm_unavailable' });
  f.vm.task = { status: 'stopped', exitStatus: 'OK' }; assert.equal((await f.follow()).power.state, 'stopped');
  // The Host's connection is dead, but nobody has noticed yet: its hold went with the VM.
  assert.equal(f.relay.hosts.has(id), true); const off = await f.row(); assert.equal(off.display.busy, false); assert.equal(off.display.changing, null);
  const reply = await f.connect(); assert.equal(reply.status, 409); assert.equal(reply.body.error.code, 'console_vm_unavailable');
  assert.equal((await f.power('start')).status, 202); assert.deepEqual(f.vm.submitted, [action, 'start']);
  assert.deepEqual((await f.connect()).body.error.details, { reason: 'power', action: 'start' });
});

test('A Windows that was shut down from inside is off too; a connection that breaks while the VM runs, or a Proxmox that does not say, is a plain end', async t => {
  const inside = await fixture(t), first = await inside.open(); inside.vm.turnOff();
  assert.deepEqual(await first.closed, { code: 1008, reason: 'console_vm_unavailable' });
  const cut = await fixture(t), second = await cut.open(); second.screen.terminate();
  assert.deepEqual(await second.closed, { code: 1008, reason: 'console_transport_closed' });
  const silent = await fixture(t, { whyMs: 60 }), third = await silent.open(); silent.vm.silent = true; third.screen.terminate();
  assert.deepEqual(await third.closed, { code: 1008, reason: 'console_transport_closed' });
  // The same silence while the desktop restarts from the app: the page is told so, and what it asks next says the same.
  const late = await fixture(t, { whyMs: 60 }), fourth = await late.open(); assert.equal((await late.power('reboot')).status, 202); late.vm.silent = true; late.vm.turnOff();
  assert.deepEqual(await fourth.closed, { code: 1008, reason: 'console_vm_restarting' }); assert.deepEqual((await late.connect()).body.error.details, { reason: 'power', action: 'reboot' });
});

test('A Console that is still being prepared, or being let go, keeps the power back and says that it is the Console', async t => {
  const f = await fixture(t); f.host.prepares = false;
  const opening = f.connect(); await until(() => f.host.asked('prepare').length === 1, 'the preparation');
  const busy = { code: 'display_in_progress', details: { reason: 'console' } }, power = async () => { const { status, body } = await f.power('stop'); assert.equal(status, 409); return { code: body.error.code, details: body.error.details }; };
  assert.deepEqual(await power(), busy); assert.deepEqual([(await f.row()).display.busy, (await f.row()).display.changing], [true, 'console']);
  f.host.answer({ ok: true, reason: 'qemu_console_active' }); const grant = (await opening).body; assert.equal(grant.qemuConsolePreparation.status, 'isolated');
  assert.deepEqual([(await f.row()).display.busy, (await f.row()).display.changing], [true, null]);
  // Closed again: the Host puts the display back, until it answers or its time is over.
  f.relay.console.release(f.store.findUser('alice'), id); assert.deepEqual(await power(), busy); assert.equal((await f.row()).display.changing, 'console');
  f.clock.time += 25001; assert.equal((await f.row()).display.changing, null); assert.equal((await f.power('stop')).status, 202);
});

test('A Console that nobody touches for an hour is closed, and what it held is free again: its place, the display, and with it a Host update that waited', async t => {
  const f = await fixture(t), open = await f.open(), waits = () => f.relay.hostUpdate.busy(id, true);
  // A sign-in with its own idle sign-out switched off; the Host holds the display and the page answers all the while.
  f.store.db.prepare('UPDATE session_activity SET idle_enabled=0').run();
  const pass = async ms => {
    for (const end = f.clock.time + ms; f.clock.time < end;) {
      f.clock.time = Math.min(end, f.clock.time + 10000); open.value.pongAt = f.clock.time;
      f.relay.revalidate(); f.host.hold(); await new Promise(resolve => setImmediate(resolve));
    }
  };
  await pass(1800000); const before = open.value.inputAt;
  open.socket.send(Buffer.from([5, 0, 0, 1, 0, 1])); await until(() => open.value.inputAt !== before, 'the move of the pointer');
  await pass(3599999); assert.equal(open.value.closed, false); assert.equal(await f.proof(open), 'isolated'); assert.equal(waits(), true);
  await pass(1); assert.deepEqual(await open.closed, { code: 1008, reason: 'console_idle' });
  await until(() => f.relay.console.grants.size === 0, 'the end of its connections');
  assert.equal(f.host.asked('cancel').length, 1); assert.equal(waits(), true, 'the Host still puts the display back');
  f.host.answer({ reason: 'qemu_console_cancelled' }); assert.equal(waits(), false); assert.equal((await f.row()).display.busy, false);
});
