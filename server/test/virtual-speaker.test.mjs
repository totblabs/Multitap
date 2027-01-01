import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { carriedFrom, carriable } from '../src/session-carry.mjs';

// virtual-speaker-v1: a Host that brings a speaker to a desktop without a sound device says so in its report, and the list
// then no longer says that the desktop has no sound. Real broker and WebSockets, a fake Proxmox, Host and client.
const origin = 'https://virtual-speaker-fixture.example', machineUuid = '12345678-1234-1234-1234-123456789af1';
const released = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, keyFrameProtocol: 'keyframe-v1' };
const speaker = { ...released, virtualSpeakerProtocol: 'virtual-speaker-v1' };

async function fixture(t, { audio0 } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const admin = store.addUser({ name: 'speaker-admin', role: 'admin', passwordHash: 'fixture-no-login' });
  store.addUser({ name: 'speaker-user', role: 'user', passwordHash: 'fixture-no-login' });
  const vm = { vmid: 910, node: 'fixture', name: 'VM 910', status: 'running', machineUuid };
  store.syncProxmox([vm], admin);
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://fixture.invalid', tokenId: 'fixture@pve!speaker', secret: 'fixture-not-real' }), admin);
  store.replaceVmAssignments('speaker-user', ['pve-910'], admin);
  const code = newToken(), hostToken = newToken(), token = newToken();
  store.issueEnrollment('pve-910', machineUuid, tokenHash(code), admin);
  store.consumeEnrollment(tokenHash(code), machineUuid, { hostname: 'Fixture VM', version: '1.1.123', tokenHash: tokenHash(hostToken) });
  store.createSession(store.findUser('speaker-user'), tokenHash(token), Date.now(), 3600000, 'client');
  // pending: the device is in the VM's settings and not in the running VM.
  const proxmox = { inventory: async () => [vm], vmConfig: async (_config, _node, _vmid, { current = false } = {}) => ({ digest: 'a'.repeat(40), ...(audio0 && !current ? { audio0 } : {}) }) };
  const server = await buildServer({ store, vault, proxmox, publicOrigin: origin, relayOptions: { heartbeatMs: 10000 }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const base = '127.0.0.1:' + server.address().port;
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const call = async (path, data) => { const response = await fetch(`http://${base}/api/v1${path}`, { method: data ? 'POST' : 'GET', headers: { Origin: origin, Authorization: 'Bearer ' + token, ...(data ? { 'Content-Type': 'application/json' } : {}) }, body: data ? JSON.stringify(data) : undefined }); return { status: response.status, body: await response.json() }; };
  const listed = async () => (await call('/desktops')).body.desktops.find(item => item.id === 'pve-910');
  async function socket(path, authorization) {
    const ws = new WebSocket(`ws://${base}/api/v1${path}`, { headers: { Authorization: authorization }, perMessageDeflate: false }), queue = [], waiting = [];
    ws.on('message', (data, binary) => { if (binary) return; queue.push(JSON.parse(data.toString('utf8'))); for (const look of [...waiting]) look(); });
    await new Promise((resolve, reject) => { ws.once('open', resolve); ws.once('error', reject); });
    ws.take = type => new Promise((resolve, reject) => {
      const look = () => { const at = queue.findIndex(value => value.type === type); if (at < 0) return; waiting.splice(waiting.indexOf(look), 1); clearTimeout(timer); resolve(queue.splice(at, 1)[0]); };
      const timer = setTimeout(() => reject(new Error('no ' + type)), 5000); waiting.push(look); look();
    });
    return ws;
  }
  const host = async capabilities => {
    const ws = await socket('/hosts/channel', 'Host ' + hostToken);
    ws.say = async value => { ws.send(JSON.stringify({ type: 'host.capabilities', capabilities: value })); assert.equal((await ws.take('host.capabilities.ack')).accepted, true); };
    await ws.say(capabilities); return ws;
  };
  const until = async (look, what) => { for (let n = 0; n < 200; n++) { const value = await look(); if (value) return value; await new Promise(resolve => setTimeout(resolve, 20)); } assert.fail(what); };
  // The first look at the list asks Proxmox; the state is there shortly after.
  assert.equal((await until(async () => { const row = await listed(); return row.audio ? row : null; }, 'Proxmox was not read')).audio.state, audio0 ? 'pending' : 'absent');
  return { server, call, listed, host, socket, token, until };
}

test('a desktop whose Host brings a speaker is no longer listed as one without sound, whatever Proxmox has', async t => {
  for (const audio0 of [undefined, 'device=ich9-intel-hda,driver=none']) {
    const f = await fixture(t, { audio0 }), before = { state: audio0 ? 'pending' : 'absent', canAdd: false }, host = await f.host(speaker);
    const row = await f.listed();
    assert.equal('audio' in row, false, 'released clients read no field as no badge');
    assert.equal(row.host.capabilities.virtualSpeakerProtocol, 'virtual-speaker-v1');
    assert.equal(row.vmAudioProtocol, 'vm-audio-v1'); assert.equal(row.soundCardAddAllowed, false, 'the rest of the row is as it was');
    // Its USB driver is gone: the Host stops saying it, and the list says again what Proxmox has.
    await host.say(released); assert.deepEqual((await f.listed()).audio, before);
    await host.say(speaker); assert.equal('audio' in await f.listed(), false);
    // Nothing is kept of a Host that is away: as before. What a server holds after its own restart is the same, until the Host's first report.
    host.terminate(); await f.until(async () => !(await f.listed()).host.connected, 'the Host did not go');
    assert.deepEqual((await f.listed()).audio, before);
    await f.host(speaker); assert.equal('audio' in await f.listed(), false);
  }
});

test('a Host without the word, and a word this server does not know, leave the list as it was', async t => {
  const f = await fixture(t), host = await f.host(released);
  for (const value of [undefined, 'virtual-speaker-v2', true, 1, null, ['virtual-speaker-v1'], { protocol: 'virtual-speaker-v1' }]) {
    await host.say(value === undefined ? released : { ...released, virtualSpeakerProtocol: value });
    const row = await f.listed();
    assert.deepEqual(row.audio, { state: 'absent', canAdd: false }, JSON.stringify(value)); assert.equal('virtualSpeakerProtocol' in row.host.capabilities, false, JSON.stringify(value));
  }
});

test('the word goes with a stream over a restart of the server, and soundDevice of stream.stats reaches the client as the Host said it', async t => {
  const f = await fixture(t), host = await f.host({ ...speaker, hostResumeProtocol: 'host-resume-v1' });
  const granted = await f.call('/desktops/pve-910/connect', { mode: 'stream', sessionResumeProtocol: 'session-resume-v1' }); assert.equal(granted.status, 200, JSON.stringify(granted.body));
  const client = await f.socket('/sessions/' + granted.body.sessionId, 'Bearer ' + f.token), start = await host.take('session.start');
  host.send(JSON.stringify({ type: 'stream.info', sessionId: start.sessionId, codec: 'h264', width: 1920, height: 1080, sourceWidth: 1920, sourceHeight: 1080, fpsTarget: 60, audio: { sampleRate: 48000, channels: 2, format: 's16le', available: false } }));
  assert.equal((await client.take('stream.info')).audio.available, false);
  for (const soundDevice of [false, true]) {
    host.send(JSON.stringify({ type: 'stream.stats', sessionId: start.sessionId, capturedFps: 1, encodedFps: 1, bitrateKbps: 10, soundDevice }));
    assert.equal((await client.take('stream.stats')).soundDevice, soundDevice);
  }
  const session = f.server.relay.sessions.get(start.sessionId); session.streamReady = true;
  if (carriable(f.server.relay, session)) assert.equal(carriedFrom(f.server.relay).sessions[0].host.capabilities.virtualSpeakerProtocol, 'virtual-speaker-v1');
  else assert.fail('the fixture stream is not one that goes on over a restart');
  client.terminate();
});
