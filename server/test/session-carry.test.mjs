// restart-resume-v1 (session-carry.mjs): a stream goes on over a restart of the
// server. Two real servers one after the other on one database and one folder,
// with a synthetic Host and client that come back as the real ones do.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { spawn } from 'node:child_process';
import { createSocket } from 'node:dgram';
import { once } from 'node:events';
import { connect, createServer } from 'node:net';
import { existsSync, mkdtempSync, readdirSync, rmSync, statSync, writeFileSync, readFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { ackDatagram, bindDatagram, dataDatagram } from '../src/media-udp.mjs';
import { devicePolicyKeys } from '../src/device-policy.mjs';
import { clipboardPolicyKeys } from '../src/clipboard-policy.mjs';
import { carryFile, saveCarried, takeCarried, unknownFields } from '../src/session-carry.mjs';
import { capabilities, channelHeader, desktop, machine, marked, opening, picture, request, resuming, returning, streaming, type, until } from './session-carry-peers.mjs';

async function fixture(t, relayOptions = {}) {
  const directory = mkdtempSync(join(tmpdir(), 'multitap-carry-')), store = new Store(':memory:'), vault = new Vault(randomBytes(32)), peers = [];
  store.addUser({ name: 'alice', role: 'user', passwordHash: 'fixture-unused' });
  store.syncProxmox([{ vmid: 171, node: 'fixture', name: 'VM 171', status: 'running' }], 'fixture');
  const all = keys => Object.fromEntries(keys.map(key => [key, true]));
  store.assign('alice', desktop); store.updateAssignmentPolicy('alice', desktop, { devicePolicy: all(devicePolicyKeys), clipboardPolicy: all(clipboardPolicyKeys) }, 'fixture');
  const alice = newToken(), hostToken = newToken(), code = newToken();
  store.createSession(store.findUser('alice'), tokenHash(alice), Date.now(), 3600000, 'client');
  store.issueEnrollment(desktop, machine, tokenHash(code), 'fixture');
  store.consumeEnrollment(tokenHash(code), machine, { hostname: 'Fixture', version: '9.0.0', tokenHash: tokenHash(hostToken) });
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture-only' }), 'fixture');
  const f = { store, directory, alice, hostToken, peers, server: null }; opening(f);
  f.start = async () => {
    const server = f.server = await buildServer({ store, vault, proxmox: { consoleIdentity: async () => ({}) }, publicOrigin: 'https://carry-fixture.example', logger: { error: value => assert.fail(value) },
      relayOptions: { authorizationMs: 20, carried: takeCarried(directory), udp: { host: '127.0.0.1', port: f.udpPort ?? 0, media: true, relays: { host: [{ host: '127.0.0.1', port: 9 }], client: [{ host: '127.0.0.1', port: 9 }] } }, ...relayOptions } });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); f.base = '127.0.0.1:' + server.address().port;
    await until(() => server.relay.udp.running); f.udpPort = server.relay.udp.port;
    return server;
  };
  // As index.mjs does when the process is told to stop.
  f.stop = async () => { const { server } = f; f.server = null; const count = server.relay.carry(value => saveCarried(directory, value)); await new Promise(resolve => server.close(resolve)); return count; };
  f.restart = async () => { const count = await f.stop(); await f.start(); return count; };
  t.after(async () => { for (const ws of peers) ws.terminate(); if (f.server) await new Promise(resolve => f.server.close(resolve)); store.close(); rmSync(directory, { recursive: true, force: true }); });
  await f.start();
  return f;
}
const audits = (f, event) => f.store.db.prepare('SELECT subject FROM audit_events WHERE event=? ORDER BY id').all(event).map(row => JSON.parse(row.subject));
const history = f => f.store.db.prepare('SELECT session_id,ended_at,end_reason FROM usage_connections ORDER BY id').all().map(row => ({ ...row }));
const pad = buttons => ({ type: 'gamepad.state', pad: 2, buttons, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0 });

test('A stream goes on over a restart: the client and the Host come back to it, and it is the same connection', async t => {
  const f = await fixture(t, { heartbeatMs: 100 }), first = await f.host(), s = await streaming(f, first), before = f.server.relay.sessions.get(s.id);
  for (const name of ['channelResume', 'resume', 'print', 'driveEnabled', 'driveFs', 'usb', 'gamepad', 'pointerHold', 'textInput', 'touchInput', 'penInput', 'relativeMouse', 'caret', 'cursor', 'cursorEcho', 'cursorCompose', 'backgroundVideo', 'horizontalWheel', 'displayScaleControl', 'observability', 'inputLatency', 'udpMedia', 'audioOpus', 'clipboardEnabled', 'clipboardSync', 'epochMedia', 'bitrateAdaptive', 'streamSize'])
    assert.ok(before[name], name + ' is part of this test');
  s.client.json(pad(1)); await first.take(type('gamepad.state')); await delay(250); // two heartbeats
  assert.deepEqual(unknownFields(before), [], 'every field of a session is either carried or known to begin anew');
  const plain = Object.fromEntries(Object.entries(before).filter(([, value]) => ['string', 'number', 'boolean'].includes(typeof value)));
  assert.equal(await f.stop(), 1);
  // Nobody is told anything: to both peers it is a lost connection, which they wait through.
  assert.deepEqual(await s.client.ended, { code: 1006, reason: '' }); assert.deepEqual(await first.ended, { code: 1006, reason: '' });
  assert.equal(s.client.messages.some(type('session.ended')), false); assert.equal(first.messages.some(type('session.stop')), false);
  const file = readFileSync(join(f.directory, carryFile), 'utf8');
  for (const secret of [f.alice, f.hostToken, s.token]) assert.equal(file.includes(secret), false);
  if (process.platform !== 'win32') assert.equal(statSync(join(f.directory, carryFile)).mode & 0o777, 0o600);
  await f.start();
  assert.deepEqual(readdirSync(f.directory), [], 'read once');
  const after = f.server.relay.sessions.get(s.id);
  for (const [name, value] of Object.entries(plain)) if (!['alive', 'trackTraffic', 'expiresAt', 'keyFrameRequestedAt', 'skippingVideo'].includes(name)) assert.deepEqual(after[name], value, name);
  for (const name of ['options', 'streamSize', 'source', 'clipboardPolicy', 'deviceReach', 'initialViewport']) assert.deepEqual(after[name], JSON.parse(JSON.stringify(before[name])), name);
  // Another connection finds the desktop in use, as during any short loss.
  assert.equal((await f.call(`/desktops/${desktop}/connect`, 'POST', request)).status, 409);
  const client = await f.client(s.id, resuming(s.token)), answer = await client.take(type('session.resumed'));
  assert.match(answer.token, /^[A-Za-z0-9_-]{43}$/); assert.notEqual(answer.token, s.token); assert.equal(answer.channelResumeProtocol, 'channel-resume-v1'); await client.take(type('session.resuming'));
  const second = await f.host(); second.json({ type: 'host.session.resume', sessions: [s.id] });
  assert.equal((await second.take(type('session.channels'))).state, 'back');
  assert.deepEqual(await second.take(type('host.session.resumed')), { type: 'host.session.resumed', sessionId: s.id }); await client.take(type('session.resumed'));
  assert.equal((await second.take(type('input.reset'))).sessionId, s.id, 'what was held when the server stopped is let go of');
  assert.equal((await second.take(type('stream.keyframe'))).sessionId, s.id);
  second.send(picture(s.epoch, false, 2)); second.send(picture(s.epoch, true, 3)); await client.take(marked(3)); assert.equal(client.messages.some(marked(2)), false, 'the picture starts again at a whole one');
  // The keyboard, a new size and the side channels work as before.
  client.json({ type: 'input', event: 'key', vk: 65, scan: 30, down: true, extended: false, epoch: s.epoch, sample: 1 }); assert.equal((await second.take(type('input'))).vk, 65);
  for (const kind of ['clipboard', 'print', 'drive', 'usb']) { const mine = await f.open(`/api/v1/sessions/${s.id}/${kind}`, 'Bearer ' + f.alice), theirs = await f.open(`/api/v1/hosts/sessions/${s.id}/${kind}`, 'Host ' + f.hostToken); await mine.take(type(kind + '.ready')); await theirs.take(type(kind + '.ready')); }
  client.json({ type: 'stream.resize', requestId: 'again', width: 1280, height: 720, fps: 60, monitor: '0' }); assert.equal((await second.take(type('stream.resize'))).epoch, s.epoch + 1);
  assert.deepEqual(audits(f, 'session_resume_expired'), []);
  // One connection in the history, still open until it is ended.
  assert.deepEqual(history(f), [{ session_id: s.id, ended_at: null, end_reason: null }]);
  client.json({ type: 'session.stop' }); await second.take(type('session.stop')); await until(() => history(f)[0].ended_at !== null);
  assert.equal(history(f).length, 1); assert.equal(history(f)[0].end_reason, 'client_stopped');
});

test('The Host first, then the client: what the client held is let go and the picture waits for it', async t => {
  const f = await fixture(t), s = await streaming(f, await f.host());
  s.client.json(pad(1)); await until(() => f.server.relay.sessions.get(s.id).gamepadPads?.size);
  assert.equal(await f.restart(), 1);
  const host = await f.host(); host.json({ type: 'host.session.resume', sessions: [s.id] });
  assert.equal((await host.take(type('session.channels'))).state, 'away'); await host.take(type('host.session.resumed'));
  assert.equal((await host.take(type('input.reset'))).sessionId, s.id); assert.deepEqual(await host.take(type('gamepad.state')), { ...pad(0), sessionId: s.id });
  const client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed')); assert.equal((await host.take(type('session.channels'))).state, 'back'); await host.take(type('stream.keyframe'));
  host.send(picture(s.epoch, true, 4)); await client.take(marked(4)); assert.equal(client.messages.some(type('session.resuming')), false);
  const rows = audits(f, 'session_resumed'); assert.deepEqual(rows.map(row => [row.side, row.reason]), [['host', 'host_disconnected'], ['client', 'server_stopping']]); assert.ok(rows.every(row => row.gapMs >= 0 && row.gapMs < 10_000));
});

test('A stream is carried over several restarts, each with the token of the one before', async t => {
  const f = await fixture(t), s = await streaming(f, await f.host()); let { token } = s;
  for (let n = 0; n < 3; n++) {
    assert.equal(await f.restart(), 1); const host = await returning(f, s), client = await f.client(s.id, resuming(token));
    ({ token } = await client.take(type('session.resumed'))); await host.take(type('stream.keyframe')); host.send(picture(s.epoch, true, 5)); await client.take(marked(5));
    await until(() => f.server.relay.sessions.get(s.id).resumeTokens.open.length === 1);
  }
  assert.equal(history(f).length, 1); assert.equal(history(f)[0].ended_at, null);
});

// Both sides' UDP legs, bound with the tickets of the grants they were given.
async function mediaLegs(t, f, s, host) {
  const grants = [await s.client.take(type('udp.grant')), await host.take(type('udp.grant'))];
  const peer = async () => {
    const socket = createSocket('udp4'), received = []; socket.on('message', data => received.push(data)); await new Promise(done => socket.bind(0, '127.0.0.1', done)); t.after(() => new Promise(done => socket.close(done)));
    return { received, send: data => new Promise(done => socket.send(data, f.udpPort, '127.0.0.1', done)) };
  };
  const repeated = (send, seen) => until(() => { void send(); return seen(); });
  const bound = async grant => {
    const leg = { ...await peer(), id: Buffer.from(grant.id, 'base64'), ticket: Buffer.from(grant.ticket, 'base64') }, ack = ackDatagram(leg.ticket, leg.id);
    await repeated(() => leg.send(bindDatagram(leg.ticket, leg.id)), () => leg.received.some(data => data.equals(ack))); return leg;
  };
  const passes = async (from, to, value) => { const data = dataDatagram(from.id, Buffer.from(value)); await repeated(() => from.send(data), () => to.received.some(got => got.equals(data))); };
  return { grants, peer, bound, passes, legs: [await bound(grants[0]), await bound(grants[1])] };
}

test('Media over UDP goes on where it was, from the two addresses it came from and no other', async t => {
  const f = await fixture(t), host = await f.host(), s = await streaming(f, host), { peer, passes, legs } = await mediaLegs(t, f, s, host), [mine, theirs] = legs;
  await passes(mine, theirs, 'before'); await passes(theirs, mine, 'before'); const port = f.udpPort;
  await f.stop(); const file = readFileSync(join(f.directory, carryFile), 'utf8'); assert.equal(JSON.parse(file).sessions[0].udp.length, 2);
  for (const { ticket } of legs) for (const form of ['hex', 'base64']) assert.equal(file.includes(ticket.toString(form)), false, 'no ticket is written');
  await f.start(); assert.equal(f.udpPort, port);
  // Before either side has its own connection back: only the relay is needed.
  await passes(theirs, mine, 'after'); await passes(mine, theirs, 'after'); assert.equal(f.server.relay.udp.stats().bindings, 2);
  const stranger = await peer(), forged = dataDatagram(mine.id, Buffer.from('forged')); for (let n = 0; n < 5; n++) await stranger.send(forged); await stranger.send(bindDatagram(mine.ticket, mine.id));
  await until(() => f.server.relay.udp.stats().dropped.wrong_source >= 5); await delay(50); assert.equal(theirs.received.some(got => got.equals(forged)), false); assert.equal(stranger.received.length, 0);
  // It ends with the session.
  f.server.relay.stop(f.server.relay.sessions.get(s.id), 'client_stopped'); await until(() => f.server.relay.udp.stats().bindings === 0);
  await delay(50); const late = dataDatagram(theirs.id, Buffer.from('late')); await theirs.send(late); await delay(50); assert.equal(mine.received.some(got => got.equals(late)), false);
});

// udp-rebind-v1: a phone that leaves Wi-Fi comes back over mobile data, and its datagrams from another address.
test('A client that comes back over another network takes its media there, also after a restart', async t => {
  const f = await fixture(t), host = await f.host(), s = await streaming(f, host), { grants, bound, passes, legs } = await mediaLegs(t, f, s, host), [home, theirs] = legs;
  await passes(theirs, home, 'before');
  s.client.terminate(); await until(() => f.server.relay.sessions.get(s.id).detached);
  const client = await f.client(s.id, resuming(s.token)), { token, udpRebindProtocol } = await client.take(type('session.resumed')), again = await client.take(type('udp.grant'));
  assert.equal(udpRebindProtocol, 'udp-rebind-v1', 'a phone goes on over its next network only where it hears this');
  assert.equal(again.id, grants[0].id, 'the leg it had'); assert.notEqual(again.ticket, grants[0].ticket);
  assert.deepEqual({ ...again, id: 0, ticket: 0, expiresAt: 0 }, { ...grants[0], id: 0, ticket: 0, expiresAt: 0 }, 'a client reads it as it read the first');
  await host.take(type('stream.keyframe')); assert.equal(host.messages.some(type('udp.grant')), false, 'the Host has nothing to do');
  // A client that ignores the second grant has what it had.
  await passes(theirs, home, 'ignored'); await passes(home, theirs, 'ignored');
  const asked = performance.now(), mobile = await bound(again);
  // The key frame its return asked for went to the address it left: it is asked for again, at once.
  await host.take(type('stream.keyframe')); assert.ok(performance.now() - asked < 400, 'without waiting for the next one due');
  await passes(theirs, mobile, 'mobile'); await passes(mobile, theirs, 'mobile');
  const gone = dataDatagram(home.id, Buffer.from('gone')); await home.send(gone); await delay(50); assert.equal(theirs.received.some(got => got.equals(gone)), false);
  // The server restarts, and meanwhile the phone is on Wi-Fi again: no ticket went over, and it is given one.
  await until(() => f.server.relay.sessions.get(s.id).resumeTokens.open.length === 1);
  assert.equal(await f.restart(), 1); await returning(f, s); await passes(theirs, mobile, 'after');
  const last = await f.client(s.id, resuming(token)); await last.take(type('session.resumed'));
  const back = await bound(await last.take(type('udp.grant'))); await passes(theirs, back, 'home'); await passes(back, theirs, 'home');
  assert.equal(f.server.relay.udp.stats().bindings, 2);
});

// udp-again-v1: the server that takes a stream up must know whether its media may be on UDP.
for (const [name, keyed, written, after] of [
  ['a key had passed: its legs stay', true, true, true],
  ['none had: both legs are granted anew', false, false, false],
  ['a server before this wrote nothing about it, and both legs were bound: they stay', false, undefined, true],
]) test(`UDP after a restart: ${name}`, async t => {
  const f = await fixture(t), host = await f.host(), s = await streaming(f, host), { legs: [mine, theirs], passes } = await mediaLegs(t, f, s, host);
  if (keyed) { s.client.json({ type: 'udp.key', protocol: 'udp-media-v1', publicKey: randomBytes(32).toString('base64') }); await host.take(type('udp.key')); }
  await f.stop();
  const path = join(f.directory, carryFile), file = JSON.parse(readFileSync(path, 'utf8')); assert.equal(file.sessions[0].udpKeyed, keyed); assert.equal('udpAgain' in file.sessions[0], false);
  if (written === undefined) { delete file.sessions[0].udpKeyed; writeFileSync(path, JSON.stringify(file)); }
  await f.start(); const session = f.server.relay.sessions.get(s.id); assert.equal(session.udpKeyed, after);
  const back = await returning(f, s), client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed'));
  assert.equal((await client.take(type('udp.grant'))).id, mine.id.toString('base64'), 'the leg it has, at once'); session.udpAgain.at = 0;
  if (after) { await delay(100); assert.equal(client.messages.some(type('udp.grant')) || back.messages.some(type('udp.grant')), false); await passes(theirs, mine, 'after'); return; }
  const next = [await client.take(type('udp.grant')), await back.take(type('udp.grant'))]; assert.ok(!next.some(grant => [mine, theirs].some(leg => leg.id.toString('base64') === grant.id)), 'legs of their own');
  await until(() => f.server.relay.udp.stats().bindings === 0);
});

test('Neither side is granted anything while one is away, and with its return the wait begins anew', async t => {
  const f = await fixture(t), host = await f.host(), s = await streaming(f, host), session = f.server.relay.sessions.get(s.id);
  const first = await s.client.take(type('udp.grant')); await host.take(type('udp.grant')); assert.equal(session.udpAgain.waitMs, 30000);
  s.client.terminate(); await until(() => session.detached);
  session.udpAgain = { at: 0, waitMs: 960000 }; await delay(100); assert.equal(host.messages.some(type('udp.grant')), false);
  const from = Date.now(), client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed'));
  assert.equal((await client.take(type('udp.grant'))).id, first.id, 'the leg it has, at once');
  assert.equal(session.udpAgain.waitMs, 30000); assert.ok(session.udpAgain.at >= from + 30000);
  await delay(100); assert.equal(host.messages.some(type('udp.grant')), false);
});

test('A stream nobody comes back to ends by itself, at the time the server stopped', async t => {
  const f = await fixture(t, { resumeGraceMs: 300, hostResumeGraceMs: 300 }), s = await streaming(f, await f.host()), stopped = Date.now(); assert.equal(await f.restart(), 1); assert.equal(f.server.relay.sessions.size, 1);
  await until(() => !f.server.relay.sessions.size); const [row] = history(f); assert.equal(row.session_id, s.id); assert.equal(row.end_reason, 'server_stopping'); assert.ok(Math.abs(row.ended_at - stopped) < 500);
  assert.equal(audits(f, 'session_resume_expired').length, 1); assert.equal((await f.call(`/desktops/${desktop}/connect`, 'POST', request)).body.error.code, 'host_not_registered');
});

test('Only the client comes back: it is told that the Host is gone', async t => {
  const f = await fixture(t, { hostResumeGraceMs: 600 }), s = await streaming(f, await f.host()); await f.restart(); const client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resuming'));
  assert.equal((await client.take(type('session.ended'))).reason, 'host_disconnected');
});

test('Only the Host comes back: its stream ends when the client does not', async t => {
  const f = await fixture(t, { resumeGraceMs: 600 }), s = await streaming(f, await f.host()); await f.restart(); const host = await returning(f, s);
  const stop = await host.take(type('session.stop')); assert.equal(stop.sessionId, s.id); assert.equal(stop.reason, 'server_stopping'); assert.equal(stop.sessionStopProtocol, 'stop-v1');
});

test('Every check of a resume is made by the new server too', async t => {
  await t.test('a wrong token ends the session', async t => {
    const f = await fixture(t), s = await streaming(f, await f.host()); await f.restart();
    await assert.rejects(f.client(s.id, resuming(newToken())), { status: 401 }); assert.equal(f.server.relay.sessions.size, 0);
  });
  await t.test('a Host without the stream ends it', async t => {
    const f = await fixture(t), s = await streaming(f, await f.host()); await f.restart(); const client = await f.client(s.id, resuming(s.token)), host = await f.host();
    host.json({ type: 'host.session.resume', sessions: [] }); assert.equal((await client.take(type('session.ended'))).reason, 'host_disconnected');
  });
  for (const [name, sql] of [['an assignment taken away meanwhile', 'DELETE FROM assignments'], ['a sign-in that ended meanwhile', 'DELETE FROM sessions'], ['a Host that was removed meanwhile', 'UPDATE hosts SET revoked=1']])
    await t.test(name, async t => {
      const f = await fixture(t), s = await streaming(f, await f.host()); await f.stop(); f.store.db.prepare(sql).run(); await f.start();
      assert.equal(f.server.relay.sessions.size, 0); await assert.rejects(f.client(s.id, resuming(s.token)), { status: 401 }); assert.equal(history(f)[0].end_reason, 'server_restart');
    });
  await t.test('a channel that ended for good stays closed', async t => {
    const f = await fixture(t), s = await streaming(f, await f.host()), { relay } = f.server; relay.channels.state(relay.sessions.get(s.id), 'print').final = true;
    await f.restart(); await returning(f, s); await (await f.client(s.id, resuming(s.token))).take(type('session.resumed'));
    await assert.rejects(f.open(`/api/v1/sessions/${s.id}/print`, 'Bearer ' + f.alice), { status: 409 }); (await f.open(`/api/v1/sessions/${s.id}/drive`, 'Bearer ' + f.alice)).terminate();
  });
});

test('What cannot go on ends as it always did: told, and at once', async t => {
  const told = async (f, s, host) => {
    assert.equal(existsSync(join(f.directory, carryFile)), false); assert.equal((await s.client.take(type('session.ended'))).reason, 'server_stopping');
    assert.equal((await host.take(type('session.stop'))).reason, 'server_stopping'); assert.equal((await host.ended).code, 1012); assert.equal(history(f)[0].end_reason, 'server_stopping');
  };
  const ends = async (f, s, host) => { assert.equal(await f.stop(), 0); await told(f, s, host); };
  await t.test('a client that cannot resume', async t => { const f = await fixture(t), host = await f.host(); await ends(f, await streaming(f, host, { body: { ...request, sessionResumeProtocol: undefined } }), host); });
  await t.test('a Host that cannot keep the stream', async t => { const f = await fixture(t), host = await f.host({ ...capabilities, hostResumeProtocol: undefined }); await ends(f, await streaming(f, host), host); });
  await t.test('side channels that would not come back', async t => { const f = await fixture(t), host = await f.host(); await ends(f, await streaming(f, host, { headers: {} }), host); });
  await t.test('a stream that changes its size', async t => {
    const f = await fixture(t), host = await f.host(), s = await streaming(f, host); s.client.json({ type: 'stream.resize', requestId: 'now', width: 1280, height: 720, fps: 60, monitor: '0' }); await host.take(type('stream.resize')); await ends(f, s, host);
  });
  await t.test('a field nobody thought of here', async t => { const f = await fixture(t), host = await f.host(), s = await streaming(f, host); f.server.relay.sessions.get(s.id).somethingNew = 1; await ends(f, s, host); });
  await t.test('a folder that cannot be written', async t => {
    const f = await fixture(t), host = await f.host(), s = await streaming(f, host), { server } = f;
    assert.throws(() => server.relay.carry(() => { throw Object.assign(Error('full'), { code: 'ENOSPC' }); }), { code: 'ENOSPC' }); assert.equal(server.relay.sessions.size, 1);
    f.server = null; await new Promise(done => server.close(done)); await told(f, s, host);
  });
});

test('What the Host still reports of the time before the restart does not end the stream', async t => {
  const f = await fixture(t), first = await f.host(), s = await streaming(f, first);
  s.client.json({ type: 'input', event: 'key', vk: 65, scan: 30, down: true, extended: false, epoch: s.epoch, sample: 500 }); await first.take(type('input'));
  await f.restart(); const host = await returning(f, s), client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed')); await host.take(type('stream.keyframe'));
  host.json({ type: 'input.ack', sessionId: s.id, sample: 500, ok: true, injectUs: 10, holdUs: 20 });
  client.json({ type: 'input', event: 'key', vk: 65, scan: 30, down: false, extended: false, epoch: s.epoch, sample: 501 }); assert.equal((await host.take(type('input'))).sample, 501);
  host.json({ type: 'input.ack', sessionId: s.id, sample: 501, ok: true, injectUs: 10, holdUs: 20 }); assert.equal((await client.take(type('input.ack'))).sample, 501); assert.equal(client.messages.some(type('input.ack')), false);
});

test('A client that asks the stopping server is told to ask again, not that its stream is gone', async t => {
  const f = await fixture(t), s = await streaming(f, await f.host()), [address, port] = f.base.split(':'); s.client.terminate(); await until(() => f.server.relay.sessions.get(s.id).detached);
  const socket = connect(Number(port), address); let answer = ''; socket.on('data', data => { answer += data; }); socket.on('error', () => {}); await new Promise(done => socket.once('connect', done)); await delay(50);
  const stopping = f.stop();
  socket.write(`GET /api/v1/sessions/${s.id} HTTP/1.1\r\nHost: ${f.base}\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ${randomBytes(16).toString('base64')}\r\nAuthorization: Bearer ${f.alice}\r\nX-Multitap-Resume: ${s.token}\r\n\r\n`);
  await until(() => answer.includes('\r\n')); assert.match(answer, /^HTTP\/1\.1 503 /); assert.equal(await stopping, 1); socket.destroy();
  await f.start(); await returning(f, s); await (await f.client(s.id, resuming(s.token))).take(type('session.resumed'));
});

test('The client has what is left of its own wait: a late start holds the desktop for nobody', async t => {
  const later = async (f, ms) => { await f.stop(); const path = join(f.directory, carryFile), value = JSON.parse(readFileSync(path, 'utf8')); value.at -= ms; writeFileSync(path, JSON.stringify(value)); await f.start(); };
  const f = await fixture(t), s = await streaming(f, await f.host()); await later(f, 10_000);
  const left = f.server.relay.sessions.get(s.id).detached.until - Date.now(); assert.ok(left > 4000 && left <= 7000, String(left));
  const g = await fixture(t), gone = await streaming(g, await g.host()); await later(g, 17_000);
  assert.equal(g.server.relay.sessions.size, 0); assert.equal(history(g)[0].end_reason, 'server_restart'); const host = await g.host(); host.json({ type: 'host.session.resume', sessions: [gone.id] }); const stop = await host.take(type('session.stop')); host.json({ type: 'host.session.stopped', sessionId: gone.id, sessionStopProtocol: 'stop-v1', stopRequestId: stop.stopRequestId, workerQuiescent: true, profileRequired: true, profileRestored: true }); host.json({ type: 'host.capabilities', capabilities }); await host.take(type('host.capabilities.ack'));
  assert.equal((await g.call(`/desktops/${desktop}/connect`, 'POST', request)).status, 200);
});

test('A request that does not end is ended when there are streams to hand over', async t => {
  const f = await fixture(t), { server } = f, [address, port] = f.base.split(':'), socket = connect(Number(port), address); socket.on('error', () => {}); const ended = once(socket, 'close');
  socket.write(`POST /api/v1/auth/login HTTP/1.1\r\nHost: ${f.base}\r\nContent-Type: application/json\r\nContent-Length: 100\r\n\r\n{`); await delay(100);
  f.server = null; let closed = false; const closing = new Promise(done => server.close(() => { closed = true; done(); })); await delay(200); assert.equal(closed, false);
  server.closeRequests(); await closing; await ended;
});

test('A connection that is only a ticket, and a Host without a stream, are not held up', async t => {
  const f = await fixture(t), host = await f.host(); assert.equal((await f.call(`/desktops/${desktop}/connect`, 'POST', request)).status, 200); assert.equal(await f.stop(), 0); assert.deepEqual(await host.ended, { code: 1012, reason: 'server_stopping' });
});

test('Every field the server gives a session is carried, begins anew, or belongs to a stream that is never carried', () => {
  const source = new URL('../src/', import.meta.url), given = new Set();
  for (const name of readdirSync(source)) if (name.endsWith('.mjs')) for (const [, before, after] of readFileSync(new URL(name, source), 'utf8').matchAll(/\bsession\.([a-zA-Z]+) ?(?:\?\?=|=(?![=>])|\+\+|--)|(?:\+\+|--)session\.([a-zA-Z]+)/g)) given.add(before ?? after);
  assert.ok(given.size > 60 && given.has('resizeCount') && given.has('streamReady'));
  const other = unknownFields(Object.fromEntries([...given].map(name => [name, 1]))).filter(name => !/^(?:signin|udpTrack)[A-Z]/.test(name));
  assert.deepEqual(other, ['lastTrackResizeAt']);
});

test('The file counts once, for a minute, and only whole', t => {
  const directory = mkdtempSync(join(tmpdir(), 'multitap-carry-')), path = join(directory, carryFile); t.after(() => rmSync(directory, { recursive: true, force: true }));
  const value = at => ({ format: 1, at, sessions: [] }), now = Date.now();
  assert.equal(takeCarried(directory), null);
  saveCarried(directory, value(now)); assert.deepEqual(readdirSync(directory), [carryFile]); assert.deepEqual(takeCarried(directory, now + 59_000), value(now)); assert.equal(takeCarried(directory, now), null);
  for (const bad of [JSON.stringify(value(now - 60_001)), JSON.stringify(value(now + 1)), JSON.stringify({ ...value(now), format: 2 }), JSON.stringify({ ...value(now), sessions: null }), '{"format":1', '', 'null']) { writeFileSync(path, bad); assert.equal(takeCarried(directory, now), null, bad); assert.equal(existsSync(path), false); }
  // What is left of one that was cut off is replaced, never read.
  writeFileSync(path + '.part', 'half'); assert.equal(takeCarried(directory, now), null); saveCarried(directory, value(now)); assert.deepEqual(readdirSync(directory), [carryFile]);
  assert.throws(() => saveCarried(directory, { ...value(now), sessions: ['x'.repeat(5 * 1024 * 1024)] }), /carry_too_large/);
});

// The process itself, as Docker and systemd stop it. Windows has no such signal.
test('The real entry point hands its streams over when it is told to stop', { skip: process.platform === 'win32' }, async t => {
  const directory = mkdtempSync(join(tmpdir(), 'multitap-carry-')), store = new Store(join(directory, 'broker.sqlite')), alice = newToken(), hostToken = newToken(), code = newToken(); t.after(() => rmSync(directory, { recursive: true, force: true }));
  store.addUser({ name: 'alice', role: 'user', passwordHash: 'fixture-unused' }); store.syncProxmox([{ vmid: 171, node: 'fixture', name: 'VM 171', status: 'running' }], 'fixture'); store.assign('alice', desktop);
  store.createSession(store.findUser('alice'), tokenHash(alice), Date.now(), 3600000, 'client'); store.issueEnrollment(desktop, machine, tokenHash(code), 'fixture'); store.consumeEnrollment(tokenHash(code), machine, { hostname: 'Fixture', version: '9.0.0', tokenHash: tokenHash(hostToken) }); store.close();
  const reserve = async make => { const socket = make(); await new Promise(done => socket.bind?.(0, '127.0.0.1', done) ?? socket.listen(0, '127.0.0.1', done)); const { port } = socket.address(); await new Promise(done => socket.close(done)); return port; };
  const port = await reserve(createServer), udpPort = await reserve(() => createSocket('udp4')), peers = []; t.after(() => { for (const ws of peers) ws.terminate(); });
  const env = { ...process.env, NODE_ENV: 'development', MULTITAP_DATA_DIR: directory, MULTITAP_HOST: '127.0.0.1', MULTITAP_PORT: String(port), MULTITAP_PUBLIC_ORIGIN: `http://127.0.0.1:${port}`, MULTITAP_ALLOW_INSECURE_HTTP: '1', MULTITAP_TLS_MODE: 'proxy', MULTITAP_UDP_PORT: String(udpPort), MULTITAP_UDP_HOST: '127.0.0.1' };
  for (const key of ['MULTITAP_SERVER_ACCESS_FILE', 'MULTITAP_TLS_CERT_FILE', 'MULTITAP_TLS_KEY_FILE', 'MULTITAP_UPDATE_SOCKET']) delete env[key];
  const start = async () => {
    const child = spawn(process.execPath, [fileURLToPath(new URL('../src/index.mjs', import.meta.url))], { env, stdio: ['ignore', 'pipe', 'inherit'] }); child.said = ''; child.stdout.on('data', data => { child.said += data; }); child.ended = once(child, 'exit'); t.after(() => child.kill('SIGKILL'));
    await until(() => child.said.includes('"listeners"'), 15_000); return child;
  };
  // What a peer does with the real server, in the fixture's words.
  const f = { base: '127.0.0.1:' + port, alice, hostToken, peers }; opening(f);
  let server = await start(); const first = await f.host(), s = await streaming(f, first), from = Date.now();
  server.kill('SIGTERM'); assert.deepEqual(await s.client.ended, { code: 1006, reason: '' }); assert.deepEqual(await first.ended, { code: 1006, reason: '' }); assert.deepEqual(await server.ended, [0, null]); const gone = Date.now() - from;
  assert.match(server.said, /"event":"streams_handed_over","streams":1/); assert.ok(gone < 1500, `the process needed ${gone} ms to end`); assert.equal(existsSync(join(directory, carryFile)), true);
  server = await start(); assert.match(server.said + await until(() => server.said.includes('streams_taken_over') && server.said), /"event":"streams_taken_over","streams":1/); assert.equal(existsSync(join(directory, carryFile)), false);
  const host = await returning(f, s), client = await f.client(s.id, resuming(s.token)); await client.take(type('session.resumed')); await host.take(type('stream.keyframe')); host.send(picture(s.epoch, true, 6)); await client.take(marked(6));
  // A request that never ends keeps the process for 5 s at most, so that the clients are still waiting.
  const slow = connect(port, '127.0.0.1'); slow.on('error', () => {}); slow.write('POST /api/v1/auth/login HTTP/1.1\r\nHost: 127.0.0.1:' + port + '\r\nContent-Type: application/json\r\nContent-Length: 100\r\n\r\n{'); await delay(100);
  const asked = Date.now(); server.kill('SIGTERM'); const again = await client.ended; assert.equal(again.code, 1006); assert.deepEqual(await server.ended, [0, null]); const waited = Date.now() - asked; assert.ok(waited > 4500 && waited < 7000, `the process needed ${waited} ms to end`); server = await start();
  // Killed, it can hand nothing over: the streams end, as with any server that is suddenly gone.
  server.kill('SIGKILL'); await server.ended; server = await start(); assert.equal(server.said.includes('streams_taken_over'), false); await assert.rejects(f.client(s.id, resuming(s.token)), { status: 401 }); server.kill('SIGTERM'); await server.ended;
});

test('One session that does not fit leaves the others alone', async t => {
  const f = await fixture(t), s = await streaming(f, await f.host()); await f.stop(); const path = join(f.directory, carryFile), value = JSON.parse(readFileSync(path, 'utf8'));
  value.sessions.unshift({ id: 'x' }, { ...value.sessions[0], finalChannels: null }, null); writeFileSync(path, JSON.stringify(value)); await f.start(); assert.deepEqual([...f.server.relay.sessions.keys()], [s.id]);
});
