// restart-resume-v1 on a real Docker: a stream goes on while the server under
// it is updated, its container restarted and the server restarted from the
// admin console. Started by stream-carry-docker.sh, twice:
//   seed   in the server's image, as the server's account: one desktop, one
//          user, one administrator in the new data volume. Prints the tokens.
//   run    in a network namespace of its own, so that every packet comes to the
//          published ports from outside the machine, as an app's and a Host's
//          do (Docker forwards what the machine sends itself by another way).
// The Host and the client are the synthetic ones of session-carry.test.mjs.
// Both keep sending over UDP all the time, also while nobody listens: that is
// what leaves the machine's connection tracking with an entry of a stream that
// goes nowhere.
import { execFile } from 'node:child_process';
import { createSocket } from 'node:dgram';
import { setTimeout as delay } from 'node:timers/promises';
import { promisify } from 'node:util';

const [mode, ...rest] = process.argv.slice(2);
const desktop = 'pve-171', machine = '12345678-1234-1234-1234-123456789abc';
if (mode === 'seed') {
  const { Store } = await import('/app/src/store.mjs'), { hashPassword, newToken, tokenHash } = await import('/app/src/security.mjs');
  const { devicePolicyKeys } = await import('/app/src/device-policy.mjs'), { clipboardPolicyKeys } = await import('/app/src/clipboard-policy.mjs');
  const store = new Store('/var/lib/multitap/broker.sqlite'), alice = newToken(), hostToken = newToken(), code = newToken(), password = newToken(), all = keys => Object.fromEntries(keys.map(key => [key, true]));
  store.addUser({ name: 'carry-admin', role: 'admin', passwordHash: await hashPassword(password) }); store.addUser({ name: 'alice', role: 'user', passwordHash: await hashPassword(newToken()) });
  store.syncProxmox([{ vmid: 171, node: 'fixture', name: 'VM 171', status: 'running' }], 'fixture');
  store.assign('alice', desktop); store.updateAssignmentPolicy('alice', desktop, { devicePolicy: all(devicePolicyKeys), clipboardPolicy: all(clipboardPolicyKeys) }, 'fixture');
  store.createSession(store.findUser('alice'), tokenHash(alice), Date.now(), 3600000, 'client');
  store.issueEnrollment(desktop, machine, tokenHash(code), 'fixture'); store.consumeEnrollment(tokenHash(code), machine, { hostname: 'Fixture', version: '9.0.0', tokenHash: tokenHash(hostToken) });
  store.close(); console.log(JSON.stringify({ alice, hostToken, admin: { username: 'carry-admin', password } }));
  process.exit(0);
}
const { marked, opening, picture, resuming, streaming, type, until } = await import('../../server/test/session-carry-peers.mjs');
const { ackDatagram, bindDatagram, dataDatagram } = await import('../../server/src/media-udp.mjs');
const [base, udpPort, updateScript] = rest, seeded = JSON.parse(process.env.CARRY_SEED), origin = 'http://' + base, run = promisify(execFile);
const say = (event, values = {}) => console.log('stream-carry: ' + JSON.stringify({ event, ...values }));
const fail = message => { throw Error(message); };
const f = { base, alice: seeded.alice, hostToken: seeded.hostToken, peers: [] }; opening(f);
const answers = async () => { try { return (await fetch(origin + '/healthz', { signal: AbortSignal.timeout(1000) })).ok; } catch { return false; } };
for (let left = 120; !await answers(); left--) { if (!left) fail('the server does not answer'); await delay(500); }

// One side's datagrams: a number every 20 ms, for as long as the test runs, and when each of the other side's came.
async function leg(grant, ws) {
  const socket = createSocket('udp4'), id = Buffer.from(grant.id, 'base64'), ticket = Buffer.from(grant.ticket, 'base64'), ack = ackDatagram(ticket, id), one = { arrived: [], last: -1, bound: false };
  socket.on('message', data => { if (data.equals(ack)) { one.bound = true; return; } one.arrived.push(Date.now()); one.last = data.readUInt32LE(data.length - 4); });
  socket.on('error', () => {}); // "nobody listens there", while the server is away
  await new Promise(done => socket.bind(0, '0.0.0.0', done));
  const send = data => socket.send(data, Number(udpPort), base.split(':')[0], () => {});
  for (let left = 200; !one.bound; left--) { if (!left) fail('a side could not bind its UDP address'); send(bindDatagram(ticket, id)); await delay(25); }
  let count = 0; one.timer = setInterval(() => { const number = Buffer.alloc(4); number.writeUInt32LE(count++); send(dataDatagram(id, number)); }, 20);
  one.close = () => { clearInterval(one.timer); socket.close(); };
  // The longest time without a datagram since `from`, and whether one came in the last `recent` ms.
  one.gap = from => { const times = [from, ...one.arrived.filter(at => at >= from), Date.now()]; return Math.max(...times.slice(1).map((at, index) => at - times[index])); };
  one.alive = (recent = 300) => Date.now() - (one.arrived.at(-1) ?? 0) < recent;
  return one;
}
let host = await f.host(); const s = await streaming(f, host); let client = s.client, token = s.token;
const legs = [await leg(await client.take(type('udp.grant')), client), await leg(await host.take(type('udp.grant')), host)];
await until(() => legs.every(one => one.alive())); say('streaming', { session: s.id });

// Both sides come back as the real ones do: they ask again until the server answers.
const redial = async (dial, limit) => { for (;;) { try { return await dial(); } catch (error) { if (Date.now() > limit) throw Error('not taken back: ' + (error.status ?? error.code ?? error.message)); await delay(250); } } };
let marker = 1, worst = 0;
async function through(name, act) {
  const from = Date.now(); let gone = null, back = null;
  const watch = (async () => { while (back === null) { const ok = await answers(); if (!ok && gone === null) gone = Date.now(); if (ok && gone !== null) back = Date.now(); await delay(25); } })();
  const acting = act(), [clientEnd, hostEnd] = await Promise.all([client.ended, host.ended]), lost = Date.now();
  if (clientEnd.code !== 1006 || hostEnd.code !== 1006) fail(`${name}: the stream was ended (${clientEnd.code} ${clientEnd.reason}, ${hostEnd.code} ${hostEnd.reason})`);
  const returnHost = (async () => { const ws = await redial(() => f.host(), lost + 60000); ws.json({ type: 'host.session.resume', sessions: [s.id] }); await ws.take(type('host.session.resumed'), 20000); return ws; })();
  const returnClient = (async () => { const ws = await redial(() => f.client(s.id, resuming(token)), lost + 15000), answer = await ws.take(type('session.resumed')); token = answer.token; return ws; })();
  [host, client] = await Promise.all([returnHost, returnClient]); const resumed = Date.now(); marker++;
  await host.take(type('stream.keyframe')); host.send(picture(s.epoch, true, marker)); await client.take(marked(marker)); const shown = Date.now();
  await acting; await watch; // the tool that did it has finished as well
  const limit = Date.now() + 10000; while (!legs.every(one => one.alive()) && Date.now() < limit) await delay(50);
  const udp = legs.map(one => one.alive() ? one.gap(from) : null), row = { step: name, lostAfterMs: lost - from, noAnswerMs: back - gone, resumedMs: resumed - lost, pictureMs: shown - lost, udpToClientMs: udp[0], udpToHostMs: udp[1] };
  say('carried', row); worst = Math.max(worst, row.pictureMs);
  if (udp.includes(null)) fail(name + ': UDP did not come back on the addresses both sides had');
  if (shown - lost > 15000) fail(name + ': longer than an app waits');
  await delay(2000);
}
// The console's own restart: the process ends inside its container and is started again there.
async function consoleRestart() {
  const headers = { Origin: origin, 'Content-Type': 'application/json' }, signed = await fetch(origin + '/api/v1/admin/login', { method: 'POST', headers, body: JSON.stringify(seeded.admin) });
  const account = await signed.json(), cookie = signed.headers.getSetCookie().map(value => value.split(';')[0]).join('; '); if (!signed.ok) fail('the administrator could not sign in: ' + JSON.stringify(account));
  const answer = await fetch(origin + '/api/v1/admin/server-restart', { method: 'POST', headers: { ...headers, Cookie: cookie, 'X-CSRF-Token': account.csrfToken }, body: '{"confirm":true}' }); if (answer.status !== 202) fail('the restart was refused: ' + answer.status + ' ' + await answer.text());
}
const script = step => async () => { const { stdout } = await run('bash', [updateScript, step], { timeout: 120000 }); if (stdout.trim()) say('tool', { step, said: stdout.trim().slice(-300) }); };
try {
  await through('update', script('update'));
  await through('multitap update', script('command'));
  await through('container restart', script('restart'));
  await through('console restart', consoleRestart);
  say('passed', { worstPictureMs: worst });
} finally { for (const one of legs) one.close(); for (const ws of f.peers) ws.terminate(); }
process.exit(0);
