// Separate broker process. The parent only needs peer secrets over private IPC.
// No real inventory, configuration files, listening beyond loopback or disk DB.
import { randomUUID, randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { readFileSync } from 'node:fs';
import { Vault } from '../../../server/src/vault.mjs';
import { Store } from '../../../server/src/store.mjs';
import { buildServer } from '../../../server/src/http.mjs';
import { newToken, tokenHash } from '../../../server/src/security.mjs';

const n = Number(process.argv[2]);
if (!process.send || ![2, 10, 30, 50].includes(n)) process.exit(2);
process.on('disconnect', () => process.exit(2));
setTimeout(() => process.exit(2), 970_000).unref();
function fail(code) {
  if (process.connected) process.send({ type: 'failure', code }, () => process.exit(1));
  else process.exit(1);
}
process.on('uncaughtException', () => fail('broker_exception'));
process.on('unhandledRejection', () => fail('broker_rejection'));

const store = new Store(':memory:');
const vault = new Vault(randomBytes(32));
const vms = Array.from({ length: n }, (_, i) => ({
  node: 'synthetic', vmid: 60000 + i, name: 'Synthetic ' + i, status: 'running', machineUuid: randomUUID()
}));
store.syncProxmox(vms, 'synthetic');
const peers = vms.map(({ vmid, machineUuid }, i) => {
  const user = 'synthetic' + i, desktop = 'pve-' + vmid;
  store.addUser({ name: user, passwordHash: tokenHash(newToken()) });
  store.assign(user, desktop);
  const client = newToken(), host = newToken(), enrollment = tokenHash(newToken());
  if (!store.createSession(store.findUser(user), tokenHash(client), Date.now(), 3_600_000)) throw Error();
  store.issueEnrollment(desktop, machineUuid, enrollment, 'synthetic');
  store.consumeEnrollment(enrollment, machineUuid, {
    hostname: 'Synthetic' + i, version: '0.2.0', tokenHash: tokenHash(host)
  });
  return { index: i + 1, desktop, machineUuid, client, host };
});
const server = await buildServer({
  store, vault, proxmox: Object.freeze({}), publicOrigin: 'https://fixture.invalid',
  logger: { error() { fail('broker_error'); } }
});
server.listen(0, '127.0.0.1');
await once(server, 'listening');
if (server.address().address !== '127.0.0.1') throw Error();
const version = JSON.parse(readFileSync(new URL('../../../server/package.json', import.meta.url))).version;
process.send({ type: 'ready', port: server.address().port, version, peers });

const relay = server.relay, mib = 1024 * 1024;
let baseline, queueHigh = 0, queueSamples = 0, lastCpu = process.cpuUsage(), lastAt = performance.now();
function sample() {
  if (baseline) {
    if (relay.hosts.size !== n || relay.sessions.size !== n ||
        baseline.some(s => relay.sessions.get(s.id) !== s)) return fail('broker_session_changed');
  }
  for (const s of relay.sessions.values()) queueHigh = Math.max(queueHigh, s.ws?.bufferedAmount ?? 0);
  for (const h of relay.hosts.values()) queueHigh = Math.max(queueHigh, h.ws.bufferedAmount);
  queueSamples++;
  if (queueHigh >= 4 * mib) return fail('relay_queue_limit');
  if (process.memoryUsage.rss() > 512 * mib) return fail('broker_memory_limit');
}
function report() {
  sample();
  const at = performance.now(), cpu = process.cpuUsage(), ms = at - lastAt;
  const cpuMs = (cpu.user + cpu.system - lastCpu.user - lastCpu.system) / 1000;
  process.send({
    type: 'resource', ms, cpuMs, rssBytes: process.memoryUsage.rss(),
    sessions: relay.sessions.size, clients: [...relay.sessions.values()].filter(s => s.ws).length,
    hosts: relay.hosts.size, queueHigh, queueSamples
  });
  lastAt = at; lastCpu = cpu; queueHigh = 0; queueSamples = 0;
}
const probe = setInterval(sample, 100), metrics = setInterval(report, 1000);
process.on('message', async message => {
  if (message === 'initial' || message === 'resume' || message === 'check') {
    if (message === 'initial') baseline = [...relay.sessions.values()];
    sample();
    if (!baseline || baseline.length !== n || new Set(baseline.map(s => s.desktopId)).size !== n ||
        baseline.some(s => !s.ws || !s.streamReady || s.detached)) return fail('session_count');
    process.send({ type: message });
  } else if (message === 'drain') {
    report(); baseline = null;
    process.send({ type: 'drain' });
  } else if (message === 'done') {
    clearInterval(probe); clearInterval(metrics);
    // The peer can observe its own close before this process gets the final
    // socket event. Record that gap and require actual teardown, unassisted.
    const sessions = relay.sessions.size, hosts = relay.hosts.size;
    const start = performance.now();
    while ((relay.sessions.size || relay.hosts.size) && performance.now() - start < 2000) {
      await new Promise(resolve => setTimeout(resolve, 5));
    }
    process.send({ type: 'cleanup', sessions, hosts, ms: performance.now() - start });
    if (relay.sessions.size || relay.hosts.size) return fail('broker_leftovers');
    await new Promise(resolve => server.close(resolve));
    store.close();
    process.send({ type: 'done' }, () => process.exit(0));
  } else fail('unexpected_command');
});
