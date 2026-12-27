// host-auto-update-v1 (host-auto-update.mjs): the rules over the real HostUpdates with a clock the test holds and a stand-in relay,
// then the real broker with stand-in Hosts and a real connection.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WebSocket } from 'ws';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { HostUpdates } from '../src/host-update.mjs';
import { HostAutoUpdates, hostAutoUpdateVerdict, hostAutoUpdateSetting, hostAutoUpdateRoundSetting } from '../src/host-auto-update.mjs';
import { backupExcludedSettings } from '../src/backup-database.mjs';

const minute = 60000, look = 15000;
const live = ['waiting', 'dispatched', 'accepted', 'downloading', 'verifying', 'installing'];
const entry = version => ({ product: 'host', format: 'installer', version, filename: `Multitap-Host-${version}-windows-x64.exe`, url: `/downloads/Multitap-Host-${version}-windows-x64.exe`, sha256: 'a'.repeat(64), size: 1000 });

// The relay reduced to what the two modules read: Hosts, connections, console grants, the settings and the audit log.
// The Hosts' messages are given to the real HostUpdates as the relay gives them.
function world({ desktops = {}, latest = '2.0.0', settings = {}, options = {} } = {}) {
  const w = { time: 1_000_000, latest, audits: [], sent: [], settings: new Map(Object.entries(settings)), kinds: new Map(), busy: new Set(), hosts: new Map(), sessions: new Map(), grants: new Map() };
  w.connect = (id, version = '1.0.0') => { const host = { identity: { id: 'h-' + id, desktop_id: id, version }, tokenHash: 't-' + id, ws: { readyState: 1 }, updateProtocol: 'host-update-v1' }; w.hosts.set(id, host); return host; };
  for (const [id, d] of Object.entries(desktops)) {
    w.kinds.set(id, d.kind ?? 'vm'); if (d.busy) w.busy.add(id);
    if (d.connected !== false) { const host = w.connect(id, d.version); if (d.supported === false) host.updateProtocol = undefined; }
  }
  const store = {
    setting: key => w.settings.get(key), keepSetting: (key, value) => { w.settings.set(key, value); }, transaction: action => action(),
    audit: (event, actor, subject) => { w.audits.push({ event, actor, subject }); }, hostSeen() {},
    authenticateHost: hash => ({ id: 'h-' + hash.slice(2), desktop_id: hash.slice(2) }),
    registeredHostIds: () => new Set(w.kinds.keys()), registeredVmTargets: () => [...w.kinds].filter(([, kind]) => kind === 'vm').map(([id]) => ({ desktopId: id })),
  };
  w.relay = { store, hosts: w.hosts, sessions: w.sessions, console: { grants: w.grants }, displayBusy: new Map(), powerBusy: id => w.busy.has(id), sessionStop: { blocked: () => false },
    send: (ws, value) => { w.sent.push({ type: value.type, to: [...w.hosts].find(([, host]) => host.ws === ws)?.[0], value }); return true; } };
  // A broker (again): its operations are in memory, the settings and the audit log stay.
  w.make = () => {
    w.auto?.close(); w.updates?.close();
    w.updates = new HostUpdates(w.relay, { catalog: async () => (w.latest ? [entry(w.latest)] : []), now: () => w.time, tickMs: 3600000, catalogMs: 0 });
    w.auto = new HostAutoUpdates(w.relay, w.updates, { now: () => w.time, ...options }); return w.auto;
  };
  w.close = () => { w.auto.close(); w.updates.close(); };
  w.step = async (ms = 0) => { w.time += ms; w.updates.tick(); await w.auto.tick(); return w.auto.view(); };
  w.asked = () => w.sent.filter(message => message.type === 'host.update.start').map(message => message.to);
  w.own = () => w.audits.filter(row => row.event.startsWith('host_auto_update'));
  w.op = id => w.updates.operations.get(id);
  w.say = (id, state, more = {}) => w.updates.message(w.hosts.get(id), { type: 'host.update.status', requestId: w.op(id).id, state, ...more });
  // The Host starts its installer and goes away for it.
  w.install = id => { for (const state of ['accepted', 'downloading', 'verifying', 'installing']) w.say(id, state); w.hosts.delete(id); };
  // It connects again on `version`; with `result` it names how its last request ended.
  w.back = (id, version = w.latest, result = true) => {
    const operation = w.op(id), host = w.connect(id, version), done = version === operation?.targetVersion;
    w.updates.message(host, { type: 'host.update.hello', protocol: 'host-update-v1', version, ...(result && operation ? { result: { requestId: operation.id, state: done ? 'completed' : 'failed', code: done ? '' : 'install_failed', version } } : {}) });
    return host;
  };
  w.update = id => { w.install(id); return w.back(id); };
  w.use = (id, on = true) => { if (on) w.sessions.set('s-' + id, { id: 's-' + id, desktopId: id, userId: 'u', mode: 'stream', streamReady: true }); else w.sessions.delete('s-' + id); };
  // The first look, then the idle time and one look more: the earliest moment anything may be asked.
  w.idle = async () => { await w.step(); await w.step(10 * minute); return w.step(look); };
  w.make();
  return w;
}
const on = { [hostAutoUpdateSetting]: '1' };
const five = { a: {}, b: {}, c: {}, d: {}, e: {} };
const brief = view => ({ state: view.state, first: view.first, updating: view.updating, remaining: view.remaining, needsPerson: view.needsPerson });

test('every way an asked update can end has one verdict, and after the installer began every other end is a failure', () => {
  const verdict = (status, code = '', began = false) => hostAutoUpdateVerdict({ status, code }, began);
  for (const status of live) { assert.equal(verdict(status, status === 'waiting' ? 'session_active' : ''), 'running', status); assert.equal(verdict(status, '', true), 'running'); }
  for (const [status, code] of [['completed', ''], ['completed', 'result_unreported'], ['completed', 'restart_required'], ['rejected', 'same_version'], ['rejected', 'not_newer']]) { assert.equal(verdict(status, code), 'done', code); assert.equal(verdict(status, code, true), 'done', code); }
  for (const [status, code] of [['expired', 'wait_expired'], ['rejected', 'busy'], ['rejected', 'session_active']]) assert.equal(verdict(status, code), 'occupied', code);
  for (const [status, code] of [['unknown', 'host_disconnected'], ['failed', 'download_failed'], ['unknown', 'host_no_response'], ['unknown', 'host_no_progress']]) { assert.equal(verdict(status, code), 'unreached', code); assert.equal(verdict(status, code, true), 'failed', code + ' after the installer began'); }
  for (const [status, code] of [['failed', 'install_failed'], ['failed', 'hash_mismatch'], ['rejected', 'signature_invalid'], ['failed', 'driver_install_required'], ['failed', 'certificate_trust_required'], ['unknown', 'host_not_returned'],
    ['unknown', 'install_result_missing'], ['rejected', 'invalid_request'], ['failed', '']]) assert.equal(verdict(status, code), 'failed', code);
  // An installer that waits for another installation is under way, and one that never came to its turn changed nothing.
  assert.equal(verdict('installing', 'installer_waiting', true), 'running');
  for (const began of [false, true]) assert.equal(verdict('failed', 'installer_busy', began), 'occupied', 'installer_busy, began ' + began);
});

test('another program being installed on a desktop is not the new version\'s fault: that desktop is asked again later, and the others are updated meanwhile', async t => {
  const w = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  for (const state of ['accepted', 'downloading', 'verifying', 'installing']) w.say('a', state);
  // Its installer waits for the other one: the Host runs on, and nobody else is asked yet.
  w.say('a', 'installing', { code: 'installer_waiting' });
  let view = await w.step(5 * minute); assert.deepEqual(brief(view), { state: 'first', first: 'a', updating: 1, remaining: 1, needsPerson: 0 });
  assert.equal(w.op('a').code, 'installer_waiting');
  w.say('a', 'failed', { code: 'installer_busy' });
  view = await w.step(look);
  assert.deepEqual(w.asked(), ['a', 'b'], 'another desktop goes first'); assert.deepEqual({ ...brief(view), failed: view.failed, stoppedBy: view.stoppedBy }, { state: 'first', first: 'b', updating: 1, remaining: 1, needsPerson: 0, failed: [], stoppedBy: null });
  assert.deepEqual(w.own(), [], 'the version was not stopped');
  w.update('b'); await w.step(look); await w.step(2 * minute);
  // Its idle time again, then once more.
  assert.deepEqual(w.asked(), ['a', 'b']); await w.step(8 * minute); await w.step(look); assert.deepEqual(w.asked(), ['a', 'b', 'a']);
  w.update('a'); view = await w.step(look); assert.deepEqual({ ...brief(view), failed: view.failed }, { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 0, failed: [] });
});

test('a desktop where something is always being installed is left to a person after two tries, and stops nothing', async t => {
  const w = world({ desktops: { a: {} }, settings: on }); t.after(w.close);
  await w.idle();
  for (let round = 0; round < 2; round++) {
    assert.equal(w.asked().length, round + 1); for (const state of ['accepted', 'downloading', 'verifying', 'installing']) w.say('a', state);
    w.say('a', 'failed', { code: 'installer_busy' }); await w.step(look); await w.step(10 * minute); await w.step(look);
  }
  const view = await w.step(30 * minute);
  assert.equal(w.asked().length, 2); assert.deepEqual({ ...brief(view), failed: view.failed }, { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 1, failed: [] });
  assert.deepEqual(w.own(), []);
});

test('off unless turned on: nothing is asked, and the bookkeeping row never travels in a backup', async t => {
  const w = world({ desktops: five }); t.after(w.close);
  assert.deepEqual(w.auto.view(), { protocol: 'host-auto-update-v1', enabled: false, state: 'off' });
  for (let i = 0; i < 6; i++) await w.step(10 * minute);
  assert.deepEqual(w.asked(), []); assert.deepEqual(w.audits, []);
  assert.equal(backupExcludedSettings.includes(hostAutoUpdateRoundSetting), true);
  assert.equal(backupExcludedSettings.includes(hostAutoUpdateSetting), false, 'the switch itself is a setting a restore brings back');
  // Its durations are measured on a clock that only goes forward, not on the date.
  const plain = new HostAutoUpdates(w.relay, w.updates);
  assert.ok(plain.startedAt < 1e11); assert.ok(plain.now() >= plain.startedAt);
  // A second one on the same HostUpdates neither takes the first one's place nor, closed, takes its ears away.
  assert.equal(w.updates.watchers.size, 2); plain.close(); assert.deepEqual([...w.updates.watchers], [w.auto.hook]);
});

test('one desktop first; the others only after its Host ran the new version for two minutes without a break; then a few at a time', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  // A broker that has just started does not know who used what a minute ago.
  assert.equal((await w.step()).state, 'waiting'); assert.equal((await w.step(10 * minute)).state, 'waiting'); assert.deepEqual(w.asked(), [], 'ten minutes, and the look that may have missed a connection');
  let view = await w.step(look);
  assert.deepEqual(w.asked(), ['a']); assert.deepEqual({ ...brief(view), version: view.version }, { state: 'first', first: 'a', updating: 1, remaining: 4, needsPerson: 0, version: '2.0.0' });
  const start = w.sent.find(message => message.type === 'host.update.start').value;
  assert.deepEqual({ version: start.version, disconnectSessions: start.disconnectSessions }, { version: '2.0.0', disconnectSessions: false });
  assert.deepEqual(w.audits, [{ event: 'host_update_requested', actor: 'server', subject: 'a:1.0.0>2.0.0:auto' }]);
  // While the first one runs, and while it is away for its installer, nobody else is asked.
  for (const state of ['accepted', 'downloading', 'verifying', 'installing']) { w.say('a', state); await w.step(look); }
  w.hosts.delete('a'); await w.step(minute); assert.deepEqual(w.asked(), ['a']);
  // Back on the new version: watched for settleMs before the rest.
  w.back('a');
  view = await w.step(look); assert.deepEqual(brief(view), { state: 'checking', first: 'a', updating: 0, remaining: 4, needsPerson: 0 });
  view = await w.step(minute); assert.equal(view.state, 'checking'); assert.deepEqual(w.asked(), ['a']);
  view = await w.step(minute);
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']); assert.deepEqual(brief(view), { state: 'updating', first: null, updating: 3, remaining: 1, needsPerson: 0 });
  // One ends: its place goes to the next.
  w.update('b'); view = await w.step(look);
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'e']); assert.equal(view.updating, 3); assert.equal(view.remaining, 0, 'the last ones are under way: none is left to ask');
  for (const id of ['c', 'd', 'e']) w.update(id);
  view = await w.step(look);
  assert.deepEqual({ ...brief(view), failed: view.failed }, { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 0, failed: [] });
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'e']); assert.deepEqual(w.own(), []);
  // The proof is kept for the version: the first desktop being switched off later changes nothing.
  assert.equal(JSON.parse(w.settings.get(hostAutoUpdateRoundSetting)).proven, true);
});

test('a first desktop whose new Host does not stay connected proves nothing: nobody else is asked, and after ten minutes the version stops', async t => {
  // It keeps coming back and going away (a Host that crashes after its start).
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  w.update('a'); let view = await w.step(look); assert.equal(view.state, 'checking');
  for (let i = 0; i < 9; i++) {
    w.hosts.delete('a'); view = await w.step(30000); w.back('a', '2.0.0', false); view = await w.step(30000);
    assert.deepEqual(brief(view), { state: 'checking', first: 'a', updating: 0, remaining: 4, needsPerson: 0 }, 'minute ' + (i + 1)); assert.deepEqual(w.asked(), ['a']);
  }
  view = await w.step(minute);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_not_returned' }]); assert.deepEqual(w.asked(), ['a']);
  assert.deepEqual(w.own(), [{ event: 'host_auto_update_stopped', actor: 'server', subject: 'a:2.0.0:host_not_returned' }]);
  for (let i = 0; i < 6; i++) await w.step(10 * minute);
  assert.deepEqual(w.asked(), ['a']); assert.equal(w.own().length, 1, 'said once');
  // It went away a minute after the update and stayed away.
  const v = world({ desktops: five, settings: on }); t.after(v.close);
  await v.idle(); v.update('a'); await v.step(minute); v.hosts.delete('a');
  for (let i = 0; i < 8; i++) assert.equal((await v.step(minute)).state, 'checking');
  assert.equal((await v.step(minute)).state, 'stopped'); assert.deepEqual(v.asked(), ['a']);
  // Away for a moment only (the proxy in front of the server restarted): the two minutes start again, and it is proven.
  const u = world({ desktops: five, settings: on }); t.after(u.close);
  await u.idle(); u.update('a'); await u.step(minute); u.hosts.delete('a'); await u.step(look); u.back('a', '2.0.0', false);
  await u.step(look); assert.equal((await u.step(minute)).state, 'checking'); assert.deepEqual(u.asked(), ['a']);
  assert.equal((await u.step(minute)).state, 'updating'); assert.equal(u.auto.round.proven, true); assert.deepEqual(u.asked(), ['a', 'b', 'c', 'd']);
});

test('requests that do not reach their Hosts: two of them before the proof stop the version, whichever desktops they were', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  // a does not answer and is gone. Whether its Host began is not known: it stays the first, and nobody is asked.
  w.hosts.delete('a'); let view = await w.step(31000);
  assert.equal(w.op('a').code, 'host_no_response'); assert.deepEqual(w.asked(), ['a']); assert.deepEqual({ state: view.state, first: view.first, failed: view.failed }, { state: 'waiting', first: null, failed: [] });
  assert.equal(w.auto.round.first, 'a');
  for (let i = 0; i < 9; i++) { await w.step(minute); assert.deepEqual(w.asked(), ['a'], 'minute ' + (i + 1)); }
  // Ten minutes away: nothing more will be learnt. Another desktop may go first, once.
  view = await w.step(minute);
  assert.deepEqual(w.asked(), ['a', 'b']); assert.equal(view.state, 'first'); assert.equal(view.first, 'b'); assert.deepEqual(view.failed, []);
  w.hosts.delete('b'); view = await w.step(31000);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'b', code: 'host_no_response' }]); assert.deepEqual(view.stoppedBy, { desktopId: 'b', code: 'host_no_response' }); assert.deepEqual(w.asked(), ['a', 'b']);
  assert.deepEqual(w.own(), [{ event: 'host_auto_update_stopped', actor: 'server', subject: 'b:2.0.0:host_no_response' }]);
  for (let i = 0; i < 4; i++) await w.step(10 * minute);
  assert.deepEqual(w.asked(), ['a', 'b']);
  // Connected and silent: nothing runs there. It waits its idle time again, is asked again, and the same desktop twice is its two tries.
  const v = world({ desktops: { a: {} }, settings: on }); t.after(v.close);
  await v.idle(); view = await v.step(31000); assert.deepEqual(v.asked(), ['a'], 'not asked again at once: a late answer has its time'); assert.equal(view.state, 'waiting');
  await v.step(10 * minute - look); assert.deepEqual(v.asked(), ['a']);
  await v.step(2 * look); assert.deepEqual(v.asked(), ['a', 'a']);
  view = await v.step(31000);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_no_response' }]); assert.deepEqual(v.asked(), ['a', 'a']);
});

test('an answer that comes after the request was given up is followed again, and nobody was asked meanwhile', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  // a's Host is held up for half a minute.
  let view = await w.step(31000);
  assert.equal(w.op('a').status, 'unknown'); assert.deepEqual(w.asked(), ['a']); assert.equal(view.state, 'waiting');
  // It had the request all along and starts now.
  w.say('a', 'accepted');
  assert.equal(w.op('a').status, 'accepted'); assert.deepEqual(w.auto.round.open, { a: w.op('a').id });
  view = await w.step(look); assert.deepEqual(brief(view), { state: 'first', first: 'a', updating: 1, remaining: 4, needsPerson: 0 }); assert.deepEqual(w.asked(), ['a']);
  w.update('a'); view = await w.step(look); assert.equal(view.state, 'checking'); assert.deepEqual(w.asked(), ['a']);
  view = await w.step(2 * minute); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']); assert.deepEqual(view.failed, []);
  // The same, and its installer breaks the Host: counted, and the version stops (when HostUpdates gives the installer up, after twenty minutes).
  const v = world({ desktops: five, settings: on }); t.after(v.close);
  await v.idle(); await v.step(31000); v.install('a');
  assert.equal(JSON.parse(v.settings.get(hostAutoUpdateRoundSetting)).spent, true);
  for (let i = 0; i < 20; i++) { view = await v.step(minute); assert.equal(view.state, 'first'); assert.deepEqual(v.asked(), ['a']); }
  view = await v.step(minute);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_not_returned' }]); assert.deepEqual(v.asked(), ['a']);
  // No answer at all, and the Host comes back on the new version: the request had arrived. Its two minutes, then the rest.
  const u = world({ desktops: five, settings: on }); t.after(u.close);
  await u.idle(); u.hosts.delete('a'); await u.step(31000); u.connect('a', '2.0.0');
  view = await u.step(look); assert.deepEqual(brief(view), { state: 'checking', first: 'a', updating: 0, remaining: 4, needsPerson: 0 }); assert.deepEqual(u.asked(), ['a']);
  await u.step(minute); view = await u.step(minute); assert.equal(u.auto.round.proven, true); assert.deepEqual(u.asked(), ['a', 'b', 'c', 'd']);
  // After the proof a late answer is followed as well, and its desktop is not asked a second time meanwhile.
  const p = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(p.close);
  await p.idle(); p.update('a'); await p.step(look); await p.step(2 * minute); assert.deepEqual(p.asked(), ['a', 'b']);
  await p.step(31000); assert.equal(p.op('b').status, 'unknown'); await p.step(minute); assert.deepEqual(p.asked(), ['a', 'b']);
  p.say('b', 'accepted'); view = await p.step(look); assert.equal(view.updating, 1); p.update('b');
  view = await p.step(look); assert.deepEqual({ ...brief(view), failed: view.failed }, { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 0, failed: [] }); assert.deepEqual(p.asked(), ['a', 'b']);
});

test('off and on while the first desktop is being watched goes on watching it', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); w.update('a'); let view = await w.step(look); assert.equal(view.state, 'checking');
  await w.auto.setEnabled(false, 'admin-1'); view = await w.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(w.asked(), ['a'], 'nobody else goes first'); assert.deepEqual(brief(view), { state: 'checking', first: 'a', updating: 0, remaining: 4, needsPerson: 0 });
  view = await w.step(2 * minute); assert.equal(w.auto.round.proven, true); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']);
  // It was updated and went away, the switch was off for half an hour and is on again: its ten minutes count from there, and without its Host the version stops.
  const v = world({ desktops: five, settings: on }); t.after(v.close);
  await v.idle(); v.update('a'); await v.step(look); v.hosts.delete('a');
  await v.auto.setEnabled(false, 'admin-1'); await v.step(30 * minute); view = await v.auto.setEnabled(true, 'admin-1');
  assert.equal(view.state, 'checking'); assert.equal(view.first, 'a'); assert.deepEqual(v.asked(), ['a']); assert.deepEqual(v.own().filter(row => row.event.endsWith('stopped')), []);
  for (let i = 0; i < 9; i++) assert.equal((await v.step(minute)).state, 'checking');
  view = await v.step(minute); assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_not_returned' }]); assert.deepEqual(v.asked(), ['a']);
  // While its installer runs: still the first over off and on, and HostUpdates' twenty minutes for an installer end it.
  const i = world({ desktops: five, settings: on }); t.after(i.close);
  await i.idle(); i.install('a');
  await i.auto.setEnabled(false, 'admin-1'); view = await i.auto.setEnabled(true, 'admin-1');
  assert.deepEqual({ state: view.state, first: view.first }, { state: 'first', first: 'a' }); assert.deepEqual(i.asked(), ['a']);
  for (let n = 0; n < 20; n++) await i.step(minute);
  assert.deepEqual(i.asked(), ['a']); view = await i.step(minute);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_not_returned' }]); assert.deepEqual(i.asked(), ['a']);
  // Off for an hour while its new Host stayed connected: turned on, that is its proof, and the same press asks the rest.
  const u = world({ desktops: five, settings: on }); t.after(u.close);
  await u.idle(); u.update('a'); await u.step(look);
  await u.auto.setEnabled(false, 'admin-1'); await u.step(60 * minute); view = await u.auto.setEnabled(true, 'admin-1');
  assert.equal(u.auto.round.proven, true); assert.deepEqual(u.asked(), ['a', 'b', 'c', 'd']); assert.equal(view.state, 'updating');
  // The same with a request that ended without an answer: still the first, nobody else.
  const s = world({ desktops: five, settings: on }); t.after(s.close);
  await s.idle(); s.hosts.delete('a'); await s.step(31000);
  await s.auto.setEnabled(false, 'admin-1'); view = await s.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(s.asked(), ['a']); assert.equal(s.auto.round.first, 'a');
});

test('a newer Host while a request is under way: what the old request is put off to is never sent later', async t => {
  const w = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  w.latest = '2.0.1'; let view = await w.step(look);
  assert.equal(view.version, '2.0.1'); assert.deepEqual(w.asked(), ['a', 'b'], 'the new round asks a desktop that has nothing under way');
  // a's Host answers the old request only now: somebody is connected there.
  w.say('a', 'deferred', { code: 'session_active' });
  assert.equal(w.op('a').status, 'expired'); assert.equal(w.op('a').code, 'wait_expired');
  w.use('a'); for (let i = 0; i < 5; i++) await w.step(look);
  w.use('a', false); for (let i = 0; i < 40; i++) await w.step(1000);
  assert.deepEqual(w.sent.filter(message => message.type === 'host.update.start' && message.to === 'a').map(message => message.value.version), ['2.0.0']);
});

test('a silent first desktop gives way after ten minutes, somebody connected to it or not; what stopped the version is named, not what failed later', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); let view = await w.step(31000); assert.deepEqual(w.asked(), ['a']);
  // Somebody connects to a and stays: that does not hold the others.
  w.use('a');
  await w.step(10 * minute - look); assert.deepEqual(w.asked(), ['a']);
  // Nothing runs at a: a desktop goes first again, the one that has waited longest. a keeps its second try for later.
  view = await w.step(2 * look); assert.deepEqual(w.asked(), ['a', 'b']); assert.equal(view.first, 'b');
  w.update('b'); await w.step(look); view = await w.step(2 * minute);
  // Those that have waited longest: a, used again when its request ended, comes after them.
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'e']); assert.equal(view.state, 'updating'); assert.equal(view.remaining, 1);
  // c fails, then d: stopped by d. e, still under way, fails after that: the stop is still d's.
  w.say('c', 'failed', { code: 'install_failed' }); w.say('d', 'failed', { code: 'hash_mismatch' });
  view = await w.step(look); assert.equal(view.state, 'stopped'); assert.deepEqual(view.stoppedBy, { desktopId: 'd', code: 'hash_mismatch' });
  w.say('e', 'failed', { code: 'install_failed' }); view = await w.step(look);
  assert.deepEqual(view.failed.map(item => item.desktopId), ['c', 'd', 'e']); assert.deepEqual(view.stoppedBy, { desktopId: 'd', code: 'hash_mismatch' });
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'e'], 'a, in use, keeps its second try');
  assert.deepEqual(w.own(), [{ event: 'host_auto_update_stopped', actor: 'server', subject: 'd:2.0.0:hash_mismatch' }]);
  assert.deepEqual(JSON.parse(w.settings.get(hostAutoUpdateRoundSetting)).stoppedBy, { desktopId: 'd', code: 'hash_mismatch' });
  // Read back by a broker that starts again, and gone when an administrator turns the switch off and on.
  w.make(); assert.deepEqual(w.auto.round.stoppedBy, { desktopId: 'd', code: 'hash_mismatch' });
  await w.auto.setEnabled(false, 'admin-1'); view = await w.auto.setEnabled(true, 'admin-1'); assert.equal(view.stoppedBy, null); assert.equal(w.auto.round.stoppedBy, null);
});

test('a catalogue that stays behind the round: said as it is, and off and on takes the version it names', async t => {
  const w = world({ desktops: { a: {}, b: { version: '1.9.0' } }, settings: on }); t.after(w.close);
  await w.idle(); w.say('a', 'failed', { code: 'install_failed' }); assert.equal((await w.step(look)).state, 'stopped');
  // The server was set back to the release before: its catalogue names 1.9.0.
  w.latest = '1.9.0'; let view = await w.step(look);
  assert.deepEqual({ state: view.state, version: view.version }, { state: 'behind', version: '1.9.0' });
  for (let i = 0; i < 3; i++) await w.step(10 * minute);
  assert.deepEqual(w.asked(), ['a']); assert.equal(w.auto.round.version, '2.0.0');
  await w.auto.setEnabled(false, 'admin-1'); view = await w.auto.setEnabled(true, 'admin-1');
  // A round of its own for 1.9.0: a's failure was about 2.0.0, and b already runs 1.9.0.
  assert.equal(w.auto.round.version, '1.9.0'); assert.deepEqual({ state: view.state, version: view.version, first: view.first, failed: view.failed }, { state: 'first', version: '1.9.0', first: 'a', failed: [] });
  assert.deepEqual(w.sent.filter(message => message.type === 'host.update.start').map(message => message.value.version), ['2.0.0', '1.9.0']);
  // Only that press takes it: the catalogue going back again later waits as before.
  w.latest = '1.8.0'; view = await w.step(look); assert.equal(view.state, 'behind'); assert.equal(w.auto.round.version, '1.9.0');
});

test('a request that breaks after it was made is still followed', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.step(); await w.step(10 * minute);
  const send = w.relay.send; let broken = 0;
  w.relay.send = (ws, value) => { if (value.type === 'host.update.start' && !broken++) throw new Error('fixture: the channel broke'); return send(ws, value); };
  await w.step(look);
  // Its operation exists (HostUpdates had stored it): counted as a try, and the first desktop.
  const operation = w.op('a'); assert.equal(operation.source, 'auto'); assert.equal(operation.status, 'dispatched');
  assert.deepEqual(w.auto.round.open, { a: operation.id }); assert.equal(w.auto.round.tries.a, 1); assert.equal(w.auto.round.first, 'a');
  assert.equal(JSON.parse(w.settings.get(hostAutoUpdateRoundSetting)).first, 'a');
  let view = await w.step(look); assert.equal(view.state, 'first'); assert.deepEqual(w.asked(), [], 'nobody else is asked beside it');
  // Its end is judged like any other.
  w.say('a', 'failed', { code: 'install_failed' }); view = await w.step(look);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'install_failed' }]);
});

test('a broker that restarts after the proof goes on where it was: no first desktop again, one at a time after a failure, its failures counted', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); w.update('a'); await w.step(look); await w.step(2 * minute); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']);
  w.say('b', 'failed', { code: 'install_failed' });
  w.make();
  assert.deepEqual({ proven: w.auto.round.proven, strikes: w.auto.round.strikes, tries: w.auto.round.tries, failed: w.auto.round.failed }, { proven: true, strikes: 1, tries: { a: 1, b: 1, c: 1, d: 1 }, failed: [{ desktopId: 'b', code: 'install_failed' }] });
  // Everything counts as used at its start. Then one desktop, as before the restart, and not as a first one.
  let view = await w.idle();
  assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'c']); assert.deepEqual(brief(view), { state: 'updating', first: null, updating: 1, remaining: 2, needsPerson: 1 });
  // That was c's second try: without an answer it is the second failure, and the version stops.
  view = await w.step(31000);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'b', code: 'install_failed' }, { desktopId: 'c', code: 'host_no_response' }]); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'c']);
});

test('a broker that restarts does not forget the first desktop', async t => {
  // While it installs, and it never comes back.
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); w.install('a'); assert.equal(JSON.parse(w.settings.get(hostAutoUpdateRoundSetting)).spent, true, 'kept the moment the installer began');
  w.make();
  for (let i = 0; i < 9; i++) { const view = await w.step(minute); assert.equal(view.state, 'checking', 'minute ' + (i + 1)); assert.equal(view.first, 'a'); }
  await w.step(minute); let view = await w.step(11 * minute);
  assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'host_not_returned' }]); assert.deepEqual(w.asked(), ['a']);
  // While it installs, and it comes back on the new version: proven by its two minutes, then the rest (idle again after the restart).
  const v = world({ desktops: five, settings: on }); t.after(v.close);
  await v.idle(); v.install('a'); v.make(); v.connect('a', '2.0.0');
  await v.step(); assert.equal((await v.step(minute)).state, 'checking'); view = await v.step(minute);
  assert.equal(v.auto.round.proven, true); assert.deepEqual(v.asked(), ['a']);
  await v.step(9 * minute); assert.deepEqual(v.asked(), ['a', 'b', 'c', 'd']);
  // Only asked when the broker stopped: that request is gone with it, and a desktop goes first again.
  const u = world({ desktops: five, settings: on }); t.after(u.close);
  await u.idle(); assert.deepEqual(u.asked(), ['a']); u.make();
  view = await u.idle(); assert.equal(u.asked().length, 2); assert.equal(view.state, 'first');
  // A stop is read back too.
  const s = world({ desktops: five, settings: on }); t.after(s.close);
  await s.idle(); s.say('a', 'failed', { code: 'install_failed' }); s.make();
  view = await s.idle(); assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'install_failed' }]); assert.deepEqual(s.asked(), ['a']); assert.equal(s.own().length, 1);
});

test('the first desktop failing stops the version at once; off and on goes on without that desktop', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  w.say('a', 'failed', { code: 'install_failed' });
  // Known the moment the Host said so, not at the next look: a person's own request right after it changes nothing.
  assert.equal(w.auto.round.stopped, true);
  await w.updates.request({ actor: 'admin-1', desktopId: 'a', version: '2.0.0', source: 'admin' });
  let view = await w.step(look);
  assert.deepEqual({ ...brief(view), failed: view.failed, stoppedBy: view.stoppedBy }, { state: 'stopped', first: null, updating: 0, remaining: 4, needsPerson: 1, failed: [{ desktopId: 'a', code: 'install_failed' }], stoppedBy: { desktopId: 'a', code: 'install_failed' } });
  assert.deepEqual(w.own(), [{ event: 'host_auto_update_stopped', actor: 'server', subject: 'a:2.0.0:install_failed' }]);
  w.say('a', 'failed', { code: 'install_failed' });
  for (let i = 0; i < 5; i++) await w.step(10 * minute);
  assert.deepEqual(w.asked(), ['a', 'a'], 'the second one was the person\'s'); assert.equal(w.own().length, 1);
  // An administrator looked and turns it off and on.
  assert.equal((await w.auto.setEnabled(false, 'admin-1')).state, 'off');
  view = await w.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(w.own().slice(1), [{ event: 'host_auto_update_off', actor: 'admin-1', subject: '' }, { event: 'host_auto_update_on', actor: 'admin-1', subject: '' }]);
  // The same press already looked: another desktop goes first, and the one that failed waits for a person.
  assert.deepEqual(w.asked(), ['a', 'a', 'b']); assert.deepEqual(brief(view), { state: 'first', first: 'b', updating: 1, remaining: 3, needsPerson: 1 }); assert.equal(view.stoppedBy, null);
  w.update('b'); await w.step(look); await w.step(2 * minute);
  for (const id of ['c', 'd', 'e']) w.update(id);
  view = await w.step(look);
  assert.deepEqual(w.asked(), ['a', 'a', 'b', 'c', 'd', 'e']);
  assert.deepEqual(brief(view), { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 1 });
  // A failure the Host keeps no record of elsewhere (a refused signature) keeps its desktop out over off and on as well.
  const v = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(v.close);
  await v.idle(); v.say('a', 'rejected', { code: 'signature_invalid' }); assert.equal(v.updates.outcomes.has('a'), false);
  await v.auto.setEnabled(false, 'admin-1'); view = await v.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(v.asked(), ['a', 'b']); assert.equal(view.needsPerson, 1);
  // An end that is asked again when the installer has not begun is a failure once it has.
  const u = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(u.close);
  await u.idle(); for (const state of ['accepted', 'downloading', 'verifying', 'installing']) u.say('a', state);
  u.say('a', 'failed', { code: 'download_failed' });
  view = await u.step(look); assert.equal(view.state, 'stopped'); assert.deepEqual(view.failed, [{ desktopId: 'a', code: 'download_failed' }]); assert.deepEqual(u.asked(), ['a']);
});

test('a desktop in use is left alone until nobody has used it for ten minutes; a local PC is never asked', async t => {
  const w = world({ desktops: { a: {}, b: {}, c: { busy: true }, pc: { kind: 'pc' } }, settings: on }); t.after(w.close);
  w.use('a'); w.grants.set('g', { desktopId: 'b' });
  await w.step(); let view = await w.step(11 * minute);
  // a is streamed, b is open in the Proxmox console, c is busy with a power action, the PC is not the broker's to judge.
  assert.deepEqual(w.asked(), []); assert.deepEqual({ state: view.state, remaining: view.remaining, inUse: view.inUse, localPcs: view.localPcs }, { state: 'waiting', remaining: 3, inUse: 1, localPcs: 1 });
  w.use('a', false); w.grants.clear(); w.busy.clear();
  // c was only busy for a moment: it is the first. a and b were used a moment ago.
  view = await w.step(look); assert.deepEqual(w.asked(), ['c']);
  w.update('c'); await w.step(look); await w.step(2 * minute); assert.equal(w.auto.round.proven, true);
  await w.step(7 * minute + 30000); assert.deepEqual(w.asked(), ['c'], 'ten minutes since the last look that saw them in use, and not the look more');
  view = await w.step(look);
  assert.deepEqual(w.asked().slice().sort(), ['a', 'b', 'c']);
  for (const id of ['a', 'b']) w.update(id);
  view = await w.step(look);
  assert.deepEqual({ state: view.state, remaining: view.remaining, localPcs: view.localPcs }, { state: 'current', remaining: 0, localPcs: 1 });
  assert.equal(w.asked().includes('pc'), false);
});

test('a desktop that was just started, and one the relay says was used between two looks, wait their ten minutes', async t => {
  const w = world({ desktops: { a: {}, b: {}, n: { connected: false } }, settings: on }); t.after(w.close);
  await w.idle(); w.update('a'); await w.step(look); await w.step(2 * minute); assert.deepEqual(w.asked(), ['a', 'b']);
  // Somebody starts the VM n to use it: its Host connects.
  w.connect('n'); await w.step(look);
  // And somebody was connected to b for a few seconds while its request was on its way; the Host says it is busy.
  w.say('b', 'rejected', { code: 'busy' });
  await w.step(10 * minute); assert.deepEqual(w.asked(), ['a', 'b'], 'ten minutes after the Host of n was first seen, and after b was busy');
  await w.step(look); assert.deepEqual(w.asked().slice().sort(), ['a', 'b', 'b', 'n']);
  // The relay tells of a connection the moment it is made (a ticket, a console, a power action).
  const v = world({ desktops: { a: {} }, settings: on }); t.after(v.close);
  await v.step(); await v.step(10 * minute); v.auto.used('a'); v.auto.used(undefined);
  await v.step(look); await v.step(9 * minute + 45000); assert.deepEqual(v.asked(), []);
  await v.step(look); assert.deepEqual(v.asked(), ['a']);
});

test('while the server itself is about to be replaced no Host is asked; what was asked before goes on', async t => {
  let held = true;
  const w = world({ desktops: five, settings: on, options: { hold: () => held } }); t.after(w.close);
  await w.idle(); await w.step(30 * minute); assert.deepEqual(w.asked(), []);
  held = false; await w.step(look); assert.deepEqual(w.asked(), ['a']);
  // Held again in the middle: the first one ends and is proven, and the others wait.
  held = true; w.update('a'); for (let i = 0; i < 20; i++) await w.step(look);
  assert.deepEqual(w.asked(), ['a']); assert.equal(w.auto.view().state === 'stopped', false);
  held = false; await w.step(look); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']);
});

test('a request the Host puts off is taken back at once and never sent later; a desktop that is busy twice is left to a person, and nothing stops', async t => {
  const w = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(w.close);
  await w.idle(); assert.deepEqual(w.asked(), ['a']);
  // The Host is doing something of its own (a console on its display, its diagnostics).
  w.say('a', 'deferred', { code: 'session_active' });
  assert.equal(w.op('a').status, 'expired'); assert.equal(w.op('a').code, 'wait_expired');
  // Somebody connects, works for an hour and leaves: nothing is sent to that Host behind them.
  w.use('a'); let view = await w.step(look);
  assert.deepEqual(w.asked(), ['a', 'b'], 'another desktop goes first meanwhile'); assert.equal(view.first, 'b');
  w.update('b');
  for (let i = 0; i < 240; i++) await w.step(look);
  assert.equal(w.auto.round.proven, true, 'b proved the version meanwhile');
  w.use('a', false); for (let i = 0; i < 8; i++) await w.step(1000);
  assert.deepEqual(w.asked(), ['a', 'b']);
  // a is asked when it has been idle, is put off again, and is then a person's.
  await w.step(10 * minute); assert.deepEqual(w.asked(), ['a', 'b']);
  await w.step(look); assert.deepEqual(w.asked(), ['a', 'b', 'a']);
  w.say('a', 'deferred', { code: 'session_active' });
  view = await w.step(look); for (let i = 0; i < 3; i++) view = await w.step(10 * minute);
  assert.deepEqual(w.asked(), ['a', 'b', 'a']);
  assert.deepEqual({ ...brief(view), failed: view.failed }, { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 1, failed: [] }); assert.deepEqual(w.own(), []);
  // Off and on gives it its tries again.
  await w.auto.setEnabled(false, 'admin-1'); await w.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(w.asked(), ['a', 'b', 'a', 'a']);
});

test('once the version is proven: one failure slows it to one at a time, a second one stops it; a newer Host is a new round, an older catalogue is none', async t => {
  const w = world({ desktops: { a: {}, b: {}, c: {}, d: {}, e: {}, f: {} }, settings: on, options: { parallel: 2 } }); t.after(w.close);
  await w.idle(); w.update('a'); await w.step(look); let view = await w.step(2 * minute);
  assert.deepEqual(w.asked(), ['a', 'b', 'c']); assert.equal(view.state, 'updating');
  // The first desktop is switched off for the night: the proof stays.
  w.hosts.delete('a');
  w.say('b', 'failed', { code: 'driver_install_required' }); view = await w.step(look);
  assert.deepEqual(brief(view), { state: 'updating', first: null, updating: 1, remaining: 3, needsPerson: 1 }); assert.deepEqual(view.failed, [{ desktopId: 'b', code: 'driver_install_required' }]);
  assert.deepEqual(w.asked(), ['a', 'b', 'c'], 'one at a time now: c is still under way'); assert.deepEqual(w.own(), []);
  w.use('e'); w.use('f');
  w.update('c'); view = await w.step(look); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']); assert.equal(view.updating, 1);
  // d does not answer: it waits its idle time, is asked once more, and that is the second failure.
  view = await w.step(31000); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']); assert.equal(view.state, 'waiting'); assert.equal(view.stoppedBy, null);
  await w.step(10 * minute); view = await w.step(look); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'd']); assert.equal(view.state, 'updating');
  view = await w.step(31000);
  assert.equal(view.state, 'stopped'); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'd']); assert.deepEqual(view.stoppedBy, { desktopId: 'd', code: 'host_no_response' });
  assert.deepEqual(w.own(), [{ event: 'host_auto_update_stopped', actor: 'server', subject: 'd:2.0.0:host_no_response' }]);
  view = await w.step(10 * minute); assert.equal(view.state, 'stopped'); assert.equal(view.remaining, 2); assert.equal(view.needsPerson, 2);
  // A catalogue that names an older Host for a moment neither clears the stop nor asks for that version.
  w.latest = '1.9.0'; view = await w.step(look);
  assert.deepEqual(view, { protocol: 'host-auto-update-v1', enabled: true, idleMs: 10 * minute, settleMs: 2 * minute, state: 'behind', version: '1.9.0' });
  assert.equal(w.auto.round.version, '2.0.0'); assert.equal(w.auto.round.stopped, true); assert.equal(w.asked().length, 5);
  w.latest = '2.0.0'; assert.equal((await w.step(look)).state, 'stopped');
  // A newer Host is a new round: the stop was about the version before, and one desktop goes first again.
  w.latest = '2.0.1'; view = await w.step(look);
  assert.equal(view.version, '2.0.1'); assert.deepEqual(view.failed, []); assert.equal(view.state, 'first'); assert.equal(w.asked().length, 6);
  const kept = JSON.parse(w.settings.get(hostAutoUpdateRoundSetting)); assert.equal(kept.version, '2.0.1'); assert.equal(kept.proven, false);
});

test('turned off, nothing new is asked and what is being installed goes on; its end still counts', async t => {
  const w = world({ desktops: five, settings: on }); t.after(w.close);
  await w.idle(); w.update('a'); await w.step(look); await w.step(2 * minute); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']);
  w.install('b');
  assert.deepEqual(await w.auto.setEnabled(false, 'admin-1'), { protocol: 'host-auto-update-v1', enabled: false, state: 'off' });
  assert.equal(w.op('b').status, 'installing'); assert.equal(w.op('c').status, 'dispatched');
  w.back('b'); w.say('c', 'failed', { code: 'install_failed' }); w.update('d');
  // Three places are free and e has waited long enough: with the switch on it would have been asked.
  await w.step(30 * minute); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd']);
  assert.deepEqual(w.auto.round.failed.map(item => item.desktopId), ['c']);
  // On again: c stays with a person, and e is asked by that press.
  const view = await w.auto.setEnabled(true, 'admin-1');
  assert.deepEqual(brief(view), { state: 'updating', first: null, updating: 1, remaining: 0, needsPerson: 1 }); assert.deepEqual(w.asked(), ['a', 'b', 'c', 'd', 'e']);
  await assert.rejects(() => w.auto.setEnabled('yes', 'admin-1'), error => error.code === 'invalid_host_auto_update');
});

test('a person\'s failed attempt at this version keeps the desktop out, and it is not counted against the round', async t => {
  const w = world({ desktops: { a: {}, b: {}, c: {} }, settings: on, options: { parallel: 1 } }); t.after(w.close);
  await w.idle(); w.update('a'); await w.step(look); await w.step(2 * minute); assert.deepEqual(w.asked(), ['a', 'b']);
  // The module's request to b found it busy; an administrator then updates b by hand and it fails.
  w.say('b', 'rejected', { code: 'busy' });
  await w.updates.request({ actor: 'admin-1', desktopId: 'b', version: '2.0.0', source: 'admin' }); w.say('b', 'failed', { code: 'install_failed' });
  let view = await w.step(11 * minute);
  assert.deepEqual(view.failed, [], 'not counted against the round'); assert.deepEqual(w.asked(), ['a', 'b', 'b', 'c'], 'b is not asked a third time');
  w.update('c'); view = await w.step(look);
  assert.deepEqual(brief(view), { state: 'current', first: null, updating: 0, remaining: 0, needsPerson: 1 });
  // A desktop the round never asked whose last attempt at this version failed is left to a person too.
  const v = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(v.close);
  v.updates.outcomes.set('b', { status: 'unknown', code: 'host_not_returned', targetVersion: '2.0.0' });
  await v.idle(); v.update('a'); await v.step(look); await v.step(2 * minute); await v.step(10 * minute); assert.deepEqual(v.asked(), ['a']);
  // The failure was about an older version: this one is tried.
  v.updates.outcomes.set('b', { status: 'failed', code: 'install_failed', targetVersion: '1.9.0' });
  await v.step(look); assert.deepEqual(v.asked(), ['a', 'b']);
});

test('a desktop without its Host is marked as this module\'s for later, unless a person has to look at it', async t => {
  const w = world({ desktops: { a: {}, b: { connected: false }, c: { connected: false }, pc: { connected: false, kind: 'pc' } }, settings: on }); t.after(w.close);
  const later = () => ['a', 'b', 'c', 'pc'].filter(id => w.auto.later(id));
  assert.deepEqual(later(), [], 'nothing is said before the first look');
  // An earlier attempt at this version did not complete on c.
  w.updates.outcomes.set('c', { status: 'failed', code: 'install_failed', targetVersion: '2.0.0' });
  await w.step(); assert.deepEqual(later(), ['b']); assert.equal(w.auto.later('unknown'), false);
  // Back with an older version it is asked, and is no longer one of them.
  w.connect('b', '1.0.0'); await w.step(look); assert.deepEqual(later(), []);
  // Off, a stopped version, or nothing published: nobody is promised anything.
  w.hosts.delete('b'); await w.step(look); assert.deepEqual(later(), ['b']);
  w.auto.round.stopped = true; assert.deepEqual(later(), []); w.auto.round.stopped = false;
  await w.auto.setEnabled(false, 'admin-1'); assert.deepEqual(later(), []);
  await w.auto.setEnabled(true, 'admin-1'); assert.deepEqual(later(), ['b']);
  w.latest = null; await w.step(look); assert.deepEqual(later(), []);
  // A desktop on which the round itself failed.
  const v = world({ desktops: { a: {}, b: {} }, settings: on }); t.after(v.close);
  await v.idle(); const [first] = v.asked(); v.install(first); v.back(first, '1.0.0'); v.hosts.delete(first); await v.step(look);
  assert.deepEqual([v.auto.round.failed.map(item => item.desktopId), v.auto.later(first)], [[first], false]);
});

test('nothing published, a Host that cannot be updated remotely, and a damaged bookkeeping row', async t => {
  const none = world({ desktops: { a: {} }, latest: null, settings: on }); t.after(none.close);
  assert.equal((await none.step(20 * minute)).state, 'none'); assert.deepEqual(none.asked(), []);
  const old = world({ desktops: { a: { supported: false }, b: { connected: false } }, settings: on }); t.after(old.close);
  await old.step(); const view = await old.step(20 * minute);
  // The old Host is a person's to update, and what the switched-off VM runs is not known.
  assert.deepEqual(old.asked(), []); assert.deepEqual({ state: view.state, remaining: view.remaining, needsPerson: view.needsPerson, offline: view.offline }, { state: 'current', remaining: 0, needsPerson: 1, offline: 1 });
  for (const value of ['', 'null', '{', '[]', '{"version":7}', '{"version":"2.0.0","tries":{"../x":1,"a":"many","b":2},"failed":[{"desktopId":"a","code":"C:\\\\secret"},{"desktopId":"b","code":"install_failed"},7],"stopped":"yes","stoppedBy":{"desktopId":"b","code":"x y"},"first":{},"spent":true,"proven":1,"misses":-4,"strikes":"2"}']) {
    const w = world({ desktops: { a: {}, b: {} }, settings: { ...on, [hostAutoUpdateRoundSetting]: value } }); t.after(w.close);
    const round = w.auto.round;
    assert.equal(round.stopped, false, value); assert.equal(round.stoppedBy, null); assert.deepEqual(round.open, {}); assert.equal(round.proven, false); assert.equal(round.spent, false); assert.equal(round.misses, 0); assert.equal(round.strikes, 0);
    if (round.version) { assert.deepEqual(round.tries, { b: 2 }); assert.deepEqual(round.failed, [{ desktopId: 'b', code: 'install_failed' }]); assert.equal(round.first, null); }
  }
});

// The real broker.
const origin = 'https://host-auto-update.invalid';
const sha = version => (version.replaceAll('.', '') + 'a'.repeat(64)).slice(0, 64);
const release = version => ({ product: 'host', version, filename: `Multitap-Host-${version}-windows-x64.exe`, size: 17000000, sha256: sha(version), changelog: `Host ${version}`, releasedAt: '2026-12-24T00:00:00.000Z', url: `/downloads/Multitap-Host-${version}-windows-x64.exe`, format: 'installer' });
const caps = { service: true, interactiveSession: true, streaming: true, virtualDisplayReady: true, monitors: [{ id: '0', width: 1920, height: 1080, primary: true }] };

async function fixture(t, options = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32));
  const directory = await mkdtemp(join(tmpdir(), 'multitap-host-auto-update-'));
  await writeFile(join(directory, 'releases.json'), JSON.stringify([release('0.2.58'), release('0.2.60')]));
  const tokens = {};
  for (const [name, role, purpose] of [['admin', 'admin', 'admin'], ['alice', 'user', 'client']]) { store.addUser({ name, passwordHash: 'fixture', role }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), 3600000, purpose); }
  const machine = vmid => '00000000-1234-1234-1234-000000000' + vmid;
  const vms = [151, 152, 153].map(vmid => ({ vmid, node: 'fixture', name: 'VM' + vmid, status: 'running', machineUuid: machine(vmid) }));
  store.syncProxmox(vms, 'fixture'); store.assign('alice', 'pve-151');
  store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture');
  const hostTokens = {};
  for (const { vmid } of vms) {
    const desktop = 'pve-' + vmid, code = newToken(), uuid = machine(vmid); hostTokens[desktop] = newToken();
    store.issueEnrollment(desktop, uuid, tokenHash(code), 'fixture');
    store.consumeEnrollment(tokenHash(code), uuid, { hostname: 'fixture-' + vmid, version: '0.2.58', tokenHash: tokenHash(hostTokens[desktop]) });
  }
  // Proxmox as far as a power action and a console need it.
  const proxmox = { inventory: async () => vms, task: async () => ({ status: 'running', exitStatus: null }), consoleSnapshot: async (_config, vmid) => ({ node: 'fixture', vmid, machineUuid: machine(vmid) }),
    power: async (_config, vmid, action, { beforeSubmit } = {}) => { beforeSubmit?.(); return { node: 'fixture', task: `UPID:fixture:1:2:3:qm${action}:${vmid}:fixture@pve:` }; } };
  const server = await buildServer({ store, vault, publicOrigin: origin, downloadDir: directory, proxmox,
    relayOptions: { authorizationMs: 20, heartbeatMs: 1000 }, hostUpdateOptions: { tickMs: 20, retryMs: 0, catalogMs: 0 }, hostAutoUpdateOptions: { tickMs: 20, idleMs: 0, settleMs: 150, ...options }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); await rm(directory, { recursive: true, force: true }); });
  const base = `http://127.0.0.1:${server.address().port}`;
  const admin = async (method, path, body) => {
    const response = await fetch(base + '/api/v1/admin' + path, { method, headers: { Cookie: '__Secure-multitap-admin=' + tokens.admin, ...(method !== 'GET' ? { Origin: origin, 'X-CSRF-Token': vault.csrf(tokens.admin), 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    return { status: response.status, body: await response.json() };
  };
  const client = async (as, method, path, body) => {
    const response = await fetch(base + '/api/v1' + path, { method, headers: { Authorization: 'Bearer ' + tokens[as], ...(body !== undefined ? { 'Content-Type': 'application/json' } : {}) }, body: body === undefined ? undefined : JSON.stringify(body) });
    return { status: response.status, body: await response.json() };
  };
  async function host(desktop, { version = '0.2.58', result } = {}) {
    const ws = new WebSocket(base.replace('http:', 'ws:') + '/api/v1/hosts/channel', { headers: { Authorization: 'Host ' + hostTokens[desktop], 'X-Multitap-Host-Protocol': 'capabilities-v1' }, perMessageDeflate: false });
    await once(ws, 'open');
    const queue = [], waiting = [];
    ws.on('message', data => { const value = JSON.parse(data.toString()); const index = waiting.findIndex(w => w.predicate(value)); if (index < 0) queue.push(value); else { const w = waiting.splice(index, 1)[0]; clearTimeout(w.timer); w.resolve(value); } });
    ws.json = value => ws.send(JSON.stringify(value));
    ws.take = (predicate = () => true, ms = 3000) => { const index = queue.findIndex(predicate); if (index >= 0) return Promise.resolve(queue.splice(index, 1)[0]); return new Promise((resolve, reject) => { const w = { predicate, resolve, timer: setTimeout(() => { waiting.splice(waiting.indexOf(w), 1); reject(new Error('Timed out waiting for a Host message')); }, ms) }; waiting.push(w); }); };
    ws.seen = predicate => queue.some(predicate);
    ws.json({ type: 'host.update.hello', protocol: 'host-update-v1', version, ...(result ? { result } : {}) }); await ws.take(v => v.type === 'host.update.hello.ack');
    ws.json({ type: 'host.capabilities', capabilities: caps }); await ws.take(v => v.type === 'host.capabilities.ack');
    return ws;
  }
  const auto = async () => (await admin('GET', '/host-updates')).body.auto;
  const until = async (predicate, label) => { for (let i = 0; i < 300; i++) { const value = await auto(); if (predicate(value)) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out waiting for ' + label); };
  return { store, server, base, tokens, vault, admin, client, host, auto, until, adminId: store.findUser('admin').id };
}

test('the switch is an administrator\'s, is off at first, and what it did is in the records', async t => {
  const f = await fixture(t), hosts = {};
  for (const id of ['pve-151', 'pve-152', 'pve-153']) hosts[id] = await f.host(id);
  assert.deepEqual(await f.auto(), { protocol: 'host-auto-update-v1', enabled: false, state: 'off' });
  assert.deepEqual((await f.admin('GET', '/inventory')).body.hostUpdates.auto, { protocol: 'host-auto-update-v1', enabled: false, state: 'off' });
  await new Promise(resolve => setTimeout(resolve, 120));
  for (const ws of Object.values(hosts)) assert.equal(ws.seen(v => v.type === 'host.update.start'), false);
  const noCsrf = await fetch(f.base + '/api/v1/admin/host-updates/auto', { method: 'PUT', headers: { Cookie: '__Secure-multitap-admin=' + f.tokens.admin, Origin: origin, 'Content-Type': 'application/json' }, body: '{"enabled":true}' });
  assert.equal(noCsrf.status, 403);
  const ordinary = await fetch(f.base + '/api/v1/admin/host-updates/auto', { method: 'PUT', headers: { Cookie: '__Secure-multitap-admin=' + f.tokens.alice, Origin: origin, 'Content-Type': 'application/json' }, body: '{"enabled":true}' });
  assert.equal(ordinary.status, 401);
  assert.equal((await f.admin('POST', '/host-updates/auto', { enabled: true })).status, 405);
  assert.equal((await f.admin('PUT', '/host-updates/auto', { enabled: 'yes' })).body.error.code, 'invalid_host_auto_update');
  assert.equal((await f.admin('PUT', '/host-updates/auto', { enabled: true, idleMs: 0 })).body.error.code, 'unexpected_field');
  assert.equal(f.store.setting(hostAutoUpdateSetting), undefined);

  const turned = await f.admin('PUT', '/host-updates/auto', { enabled: true });
  assert.equal(turned.status, 200); assert.equal(turned.body.enabled, true); assert.equal(turned.body.protocol, 'host-auto-update-v1');
  assert.deepEqual(f.store.auditLog().filter(row => row.event === 'host_auto_update_on').map(row => [row.actor, row.subject]), [[f.adminId, '']]);
  // One desktop first, asked as an update that ends no connection, in the server's name.
  let view = await f.until(v => v.state === 'first', 'the first desktop');
  const first = view.first; assert.match(first, /^pve-15[123]$/);
  const start = await hosts[first].take(v => v.type === 'host.update.start');
  assert.deepEqual({ version: start.version, disconnectSessions: start.disconnectSessions, allowDowngrade: start.allowDowngrade }, { version: '0.2.60', disconnectSessions: false, allowDowngrade: false });
  const requested = f.store.auditLog().filter(row => row.event === 'host_update_requested');
  assert.deepEqual(requested.map(row => [row.actor, row.subject]), [['server', `${first}:0.2.58>0.2.60:auto`]]);
  await new Promise(resolve => setTimeout(resolve, 200));
  const others = Object.keys(hosts).filter(id => id !== first);
  for (const id of others) assert.equal(hosts[id].seen(v => v.type === 'host.update.start'), false, id + ' waits for the first');
  // The first one installs and comes back on the new version.
  hosts[first].json({ type: 'host.update.status', requestId: start.requestId, state: 'installing' });
  hosts[first].close(); await once(hosts[first], 'close');
  hosts[first] = await f.host(first, { version: '0.2.60', result: { requestId: start.requestId, state: 'completed', code: '', version: '0.2.60', rebootRequired: false } });
  for (const id of others) {
    const next = await hosts[id].take(v => v.type === 'host.update.start');
    hosts[id].close(); await once(hosts[id], 'close');
    hosts[id] = await f.host(id, { version: '0.2.60', result: { requestId: next.requestId, state: 'completed', code: '', version: '0.2.60', rebootRequired: false } });
  }
  view = await f.until(v => v.state === 'current', 'every desktop on the new version');
  assert.deepEqual({ remaining: view.remaining, updating: view.updating, failed: view.failed, version: view.version }, { remaining: 0, updating: 0, failed: [], version: '0.2.60' });
  assert.equal(f.store.auditLog().filter(row => row.event === 'host_update_completed').length, 3);
  // A desktop that is turned off says in the list that the server updates it later; the ones that are there do not.
  const listed = async () => Object.fromEntries((await f.client('alice', 'GET', '/desktops')).body.desktops.map(desktop => [desktop.id, desktop.hostUpdate.auto]));
  assert.deepEqual(await listed(), { 'pve-151': undefined });
  hosts['pve-151'].close(); await once(hosts['pve-151'], 'close');
  await f.until(v => v.offline === 1, 'the desktop that left');
  assert.deepEqual(await listed(), { 'pve-151': true });
  // Off again: said in the records, and a repeated press changes nothing.
  assert.deepEqual((await f.admin('PUT', '/host-updates/auto', { enabled: false })).body, { protocol: 'host-auto-update-v1', enabled: false, state: 'off' });
  await f.admin('PUT', '/host-updates/auto', { enabled: false });
  assert.equal(f.store.auditLog().filter(row => row.event === 'host_auto_update_off').length, 1);
  assert.equal(f.store.setting(hostAutoUpdateSetting), '0');
});

test('a first desktop whose installer fails stops the others, and the records say which desktop', async t => {
  const f = await fixture(t), hosts = {};
  for (const id of ['pve-151', 'pve-152', 'pve-153']) hosts[id] = await f.host(id);
  await f.admin('PUT', '/host-updates/auto', { enabled: true });
  const first = (await f.until(v => v.state === 'first', 'the first desktop')).first;
  const start = await hosts[first].take(v => v.type === 'host.update.start');
  hosts[first].json({ type: 'host.update.status', requestId: start.requestId, state: 'failed', code: 'install_failed' });
  const view = await f.until(v => v.state === 'stopped', 'the stop');
  assert.deepEqual(view.failed, [{ desktopId: first, code: 'install_failed' }]); assert.equal(view.remaining, 2);
  await new Promise(resolve => setTimeout(resolve, 250));
  for (const id of Object.keys(hosts).filter(id => id !== first)) assert.equal(hosts[id].seen(v => v.type === 'host.update.start'), false);
  assert.deepEqual(f.store.auditLog().filter(row => row.event === 'host_auto_update_stopped').map(row => [row.actor, row.subject]), [['server', `${first}:0.2.60:install_failed`]]);
  assert.equal(JSON.parse(f.store.setting(hostAutoUpdateRoundSetting)).stopped, true);
});

test('a desktop somebody is connected to is not asked; it is asked once the connection has ended and the idle time has passed', async t => {
  const f = await fixture(t, { idleMs: 600 }), host = await f.host('pve-151');
  const connect = await f.client('alice', 'POST', '/desktops/pve-151/connect', {}); assert.equal(connect.status, 200);
  const viewer = new WebSocket(connect.body.webSocketUrl.replace(origin.replace('https:', 'wss:'), f.base.replace('http:', 'ws:')), { headers: { Authorization: 'Bearer ' + f.tokens.alice } });
  await once(viewer, 'open'); await host.take(v => v.type === 'session.start');
  assert.equal((await f.admin('PUT', '/host-updates/auto', { enabled: true })).status, 200);
  // Far longer than the idle time: the connection is what holds it.
  await new Promise(resolve => setTimeout(resolve, 1500));
  assert.equal(host.seen(v => v.type === 'host.update.start'), false);
  const held = await f.auto(); assert.deepEqual({ state: held.state, inUse: held.inUse, remaining: held.remaining }, { state: 'waiting', inUse: 1, remaining: 1 });
  const left = performance.now(); viewer.close(); await host.take(v => v.type === 'session.stop');
  const start = await host.take(v => v.type === 'host.update.start', 5000), after = performance.now() - left;
  assert.equal(start.disconnectSessions, false); assert.ok(after >= 600, `asked ${Math.round(after)} ms after the connection was closed`);
  assert.deepEqual(f.store.auditLog().filter(row => row.event === 'host_update_requested').map(row => [row.actor, row.subject]), [['server', 'pve-151:0.2.58>0.2.60:auto']]);
});

test('the relay tells of every use the moment it happens: a connection, a power action, a console', async t => {
  // One look a minute, so nothing here is seen by a look: what is known comes from the relay's own calls.
  const f = await fixture(t, { tickMs: 60000, idleMs: 600000 }), auto = f.server.relay.hostAutoUpdate;
  const host = await f.host('pve-151'); await f.host('pve-152');
  assert.deepEqual([...auto.usedAt.keys()], []);
  // A connection that is asked for and given up at once.
  const connect = await f.client('alice', 'POST', '/desktops/pve-151/connect', {}); assert.equal(connect.status, 200);
  assert.deepEqual([...auto.usedAt.keys()], ['pve-151']);
  const viewer = new WebSocket(connect.body.webSocketUrl.replace(origin.replace('https:', 'wss:'), f.base.replace('http:', 'ws:')), { headers: { Authorization: 'Bearer ' + f.tokens.alice } });
  await once(viewer, 'open'); await host.take(v => v.type === 'session.start'); viewer.close(); await host.take(v => v.type === 'session.stop');
  // A power action an administrator asks for.
  const power = await f.admin('POST', '/desktops/pve-152/power', { action: 'reboot' });
  assert.equal(power.status, 202, JSON.stringify(power.body)); assert.deepEqual([...auto.usedAt.keys()].sort(), ['pve-151', 'pve-152']);
  // One that is refused is no use of the desktop.
  const refused = await f.admin('POST', '/desktops/pve-153/power', { action: 'explode' });
  assert.equal(refused.status, 400); assert.equal(auto.usedAt.has('pve-153'), false);
  // A Console (the Proxmox console of the VM through Multitap).
  f.store.assign('alice', 'pve-153');
  const grant = await f.server.relay.console.create(f.store.findUser('alice'), tokenHash(f.tokens.alice), 'pve-153');
  assert.equal(typeof grant.ticket, 'string'); assert.equal(auto.usedAt.has('pve-153'), true);
  f.server.relay.console.cancel(f.store.findUser('alice'), tokenHash(f.tokens.alice), 'pve-153', grant.id);
});
