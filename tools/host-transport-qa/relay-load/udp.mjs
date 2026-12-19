// How many pictures the UDP relay carries at once. Local, synthetic, bounded.
// The relay under test is the server's own UdpRelay with its own limits, alone
// in a process, so its processor time is the relay's. Simulated Hosts send
// datagrams of the product's size, a picture at a time at 60 a second, each
// picture spread over a third of its time; simulated apps count what arrives
// and how late. Nothing but loopback is used and no address is accepted.
//
//   node udp.mjs --sessions=50 --mbps=5 --seconds=15
//
// One JSON line per run: what was sent, forwarded and received, where the rest
// went (the relay's own counters, the kernel's drops at each socket), the
// relay's processor time (100 = one core) and the time on the way. Linux only:
// the kernel's drop counts and the shared monotonic clock are read there.
import { fork } from 'node:child_process';
import { createSocket } from 'node:dgram';
import { readFileSync } from 'node:fs';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { UdpRelay } from '../../../server/src/udp-relay.mjs';
import { DATA, HEADER_BYTES, MAX_DATAGRAM, bindDatagram } from '../../../server/src/media-udp.mjs';

const role = process.argv[2]?.startsWith('--') ? 'main' : process.argv[2] ?? 'main';
const FPS = 60, SPREAD = 1 / 3, SOCKET_BUFFER = 4 * 1024 * 1024;
const now = () => Number(process.hrtime.bigint() / 1000n); // us, one clock for every process
const drops = ports => {
  const wanted = new Set(ports.map(port => port.toString(16).toUpperCase().padStart(4, '0')));
  let sum = 0;
  for (const line of readFileSync('/proc/net/udp', 'latin1').split('\n').slice(1)) {
    const fields = line.trim().split(/\s+/);
    if (fields.length >= 13 && wanted.has(fields[1].split(':')[1])) sum += Number(fields[12]);
  }
  return sum;
};
const opened = socket => new Promise((resolve, reject) => {
  socket.once('error', reject); socket.bind(0, '127.0.0.1', () => resolve(socket.address().port));
});

if (role === 'relay') {
  const relay = new UdpRelay({ port: 0, host: '127.0.0.1', live: () => true, logger: { info() {}, warn(line) { process.send({ failed: line }); } } });
  while (!relay.running) await sleep(10);
  process.on('message', ({ sessions, report }) => {
    if (sessions) process.send({ port: relay.port, grants: Array.from({ length: sessions }, (_, n) => {
      const grant = relay.issue('session-' + n), leg = row => ({ id: row.id.toString('hex'), ticket: row.ticket.toString('hex') });
      return { client: leg(grant.client), host: leg(grant.host) };
    }) });
    if (report) process.send({ stats: relay.stats(), cpu: process.cpuUsage(), at: now() });
  });
} else if (role === 'receive') {
  const legs = [];
  process.on('message', async message => {
    if (message.legs) {
      for (const { id, ticket } of message.legs) {
        const socket = createSocket({ type: 'udp4', recvBufferSize: SOCKET_BUFFER });
        const leg = { socket, received: 0, late: [], port: await opened(socket) };
        socket.on('message', datagram => {
          if (datagram[0] !== DATA) return;
          leg.received++;
          if ((leg.received & 15) === 0) leg.late.push(now() - datagram.readDoubleLE(HEADER_BYTES));
        });
        socket.send(bindDatagram(Buffer.from(ticket, 'hex'), Buffer.from(id, 'hex')), message.port, '127.0.0.1');
        legs.push(leg);
      }
      process.send({ ready: true });
    }
    if (message.report) process.send({ received: legs.map(leg => leg.received), drops: drops(legs.map(leg => leg.port)), late: legs.flatMap(leg => leg.late) });
  });
} else if (role === 'send') {
  const legs = [];
  let sent = 0, behindUs = 0;
  process.on('message', async message => {
    if (message.legs) {
      for (const { id, ticket } of message.legs) {
        const socket = createSocket({ type: 'udp4', sendBufferSize: SOCKET_BUFFER });
        await opened(socket);
        socket.send(bindDatagram(Buffer.from(ticket, 'hex'), Buffer.from(id, 'hex')), message.port, '127.0.0.1');
        const datagram = Buffer.alloc(MAX_DATAGRAM);
        datagram[0] = DATA; Buffer.from(id, 'hex').copy(datagram, 1);
        legs.push({ socket, datagram, port: message.port, frame: 0, left: 0, phase: Math.random() * 1e6 / FPS });
      }
      process.send({ ready: true });
    }
    if (message.run) {
      const perFrame = message.run.mbps * 1e6 / 8 / FPS / MAX_DATAGRAM, frameUs = 1e6 / FPS, began = now(), end = began + message.run.seconds * 1e6;
      for (const leg of legs) Object.assign(leg, { next: 0, owed: 0 });
      let last = began;
      const tick = () => {
        const at = now();
        behindUs = Math.max(behindUs, at - last); last = at;
        if (at >= end) { process.send({ sent, behindUs }); return; }
        for (const leg of legs) {
          const clock = at - began - leg.phase;
          if (clock < 0) continue;
          const frame = Math.floor(clock / frameUs), within = Math.min(1, (clock - frame * frameUs) / (frameUs * SPREAD));
          const due = Math.floor((frame + within) * perFrame);
          for (; leg.next < due; leg.next++) {
            leg.datagram.writeDoubleLE(now(), HEADER_BYTES);
            leg.socket.send(Buffer.from(leg.datagram), leg.port, '127.0.0.1'); sent++;
          }
        }
        setTimeout(tick, 1);
      };
      tick();
    }
  });
} else {
  const options = Object.fromEntries(process.argv.slice(2).map(arg => /^--(sessions|mbps|seconds)=(\d{1,4})$/.exec(arg)?.slice(1) ?? process.exit(2)).map(([key, value]) => [key, Number(value)]));
  const { sessions = 10, mbps = 5, seconds = 15 } = options;
  if (process.platform !== 'linux' || sessions < 1 || sessions > 200 || mbps < 1 || mbps > 200 || seconds < 5 || seconds > 120) {
    console.error('Linux only. --sessions=1..200 --mbps=1..200 --seconds=5..120'); process.exit(2);
  }
  const self = fileURLToPath(import.meta.url), children = [];
  const start = name => { const child = fork(self, [name]); children.push(child); child.on('exit', code => { if (!finished) { console.error(name + ' ended with ' + code); process.exit(1); } }); return child; };
  let finished = false;
  const ask = (child, message, has) => new Promise(resolve => {
    const take = answer => { if (has in answer) { child.off('message', take); resolve(answer); } };
    child.on('message', take); child.send(message);
  });
  const relay = start('relay'), receivers = [start('receive'), start('receive')], senders = [start('send')];
  const { port, grants } = await ask(relay, { sessions }, 'grants');
  const share = (list, group) => group.map((_, n) => list.filter((_, index) => index % group.length === n));
  await Promise.all(share(grants.map(row => row.client), receivers).map((legs, n) => ask(receivers[n], { legs, port }, 'ready')));
  await Promise.all(share(grants.map(row => row.host), senders).map((legs, n) => ask(senders[n], { legs, port }, 'ready')));
  await sleep(300);
  const before = await ask(relay, { report: true }, 'stats');
  if (before.stats.bindings !== sessions * 2) { console.error('bound ' + before.stats.bindings + ' of ' + sessions * 2); process.exit(1); }
  const sending = senders.map(child => ask(child, { run: { mbps, seconds } }, 'sent'));
  const done = await Promise.all(sending);
  const after = await ask(relay, { report: true }, 'stats');
  await sleep(1000);
  const last = await ask(relay, { report: true }, 'stats'), got = await Promise.all(receivers.map(child => ask(child, { report: true }, 'received')));
  const sum = values => values.reduce((a, b) => a + b, 0), sent = sum(done.map(row => row.sent));
  const late = got.flatMap(row => row.late).sort((a, b) => a - b), at = share => late.length ? Math.round(late[Math.min(late.length - 1, Math.floor(late.length * share))]) : null;
  const cpuUs = after.cpu.user + after.cpu.system - before.cpu.user - before.cpu.system, spanUs = after.at - before.at;
  const forwarded = last.stats.forwarded, relayDrops = last.stats.kernel?.drops ?? null;
  finished = true;
  console.log(JSON.stringify({ sessions, mbps, seconds, sent, forwarded, received: sum(got.flatMap(row => row.received)),
    lostPct: Number((100 * (sent - forwarded) / sent).toFixed(3)), relayKernelDrops: relayDrops, relayRefused: last.stats.dropped,
    receiverKernelDrops: sum(got.map(row => row.drops)), recvBuffer: last.stats.recvBuffer,
    packetsPerSecond: Math.round(sent / seconds), relayCpuPct: Number((100 * cpuUs / spanUs).toFixed(1)), cpuUsPerPacket: Number((cpuUs / forwarded).toFixed(2)),
    lateUs: { p50: at(.5), p95: at(.95), p99: at(.99), max: at(1) }, senderPauseMs: Math.round(Math.max(...done.map(row => row.behindUs)) / 1000) }));
  for (const child of children) child.kill();
  process.exit(0);
}
