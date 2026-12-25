// server-auto-update-v1 (server-auto-update.mjs): the rules over a stand-in updater with clocks the test holds, then the real
// Docker updater with the helper's files, then the real broker and its admin page's calls.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, randomBytes, randomUUID, sign } from 'node:crypto';
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { buildServer } from '../src/http.mjs';
import { HttpError } from '../src/errors.mjs';
import { newToken, tokenHash } from '../src/security.mjs';
import { DockerConsoleUpdate } from '../src/docker-update-check.mjs';
import { backupExcludedSettings } from '../src/backup-database.mjs';
import { ServerAutoUpdate, serverAutoUpdateRoundSetting, serverAutoUpdateSetting } from '../src/server-auto-update.mjs';
import { temporaryDirectory } from './backup-fixture.mjs';

const second = 1000, minute = 60 * second, hour = 60 * minute;
const start = Date.parse('2026-12-25T00:00:00.000Z'), id = 'a'.repeat(64);
const on = { [serverAutoUpdateSetting]: '1' };
const offer = (version = '1.3.0', releasedAt = start - 2 * hour) => ({ state: 'available', latest: { version, releasedAt: new Date(releasedAt).toISOString() }, releaseId: version.replaceAll('.', '').padEnd(64, '0') });

// The updater reduced to its four calls; `says` is what it answers. The broker's process is `make`: another one keeps the settings and the records.
function world(t, { settings = on, says = offer(), options = {} } = {}) {
  const w = { wall: start, mono: 5 * hour, says: { feedConfigured: true, applySupported: true, currentVersion: '1.2.0', ...says }, settings: new Map(Object.entries(settings)), audits: [], used: false, busy: null, asked: [], checks: 0, looks: 0 };
  const store = { setting: key => w.settings.get(key), keepSetting: (key, value) => { w.settings.set(key, value); }, transaction: action => action(), audit: (event, actor, subject) => { w.audits.push([event, actor, subject]); } };
  const update = {
    status: async () => structuredClone(w.says), discover: async () => { w.looks++; return structuredClone(w.says); },
    check: async () => { w.checks++; w.onCheck?.(); return { accepted: true }; },
    apply: async input => { if (w.refuse) throw w.refuse; w.asked.push(input); w.operation = randomUUID(); w.says = { ...w.says, state: 'verifying', operationId: w.operation }; return { accepted: true, operationId: w.operation }; },
  };
  w.make = () => { w.auto?.close(); w.auto = new ServerAutoUpdate({ update, store, version: w.says.currentVersion, used: () => w.used, busy: () => w.busy, clock: () => w.wall, now: () => w.mono, tickMs: 24 * hour, firstMs: 0, ...options }); return w.auto; };
  w.step = async (ms = 0) => { w.wall += ms; w.mono += ms; await w.auto.tick(); return w.auto.view(); };
  // Minute by minute, as the broker does it.
  w.pass = async ms => { let view; for (let left = ms; left > 0; left -= minute) view = await w.step(Math.min(left, minute)); return view; };
  // The update ran: the process that comes back is the new release, or the one before it again.
  w.back = (version, says) => { w.says = { feedConfigured: true, applySupported: true, currentVersion: version, ...says }; w.mono += 3 * second; w.wall += 3 * second; return w.make(); };
  w.round = () => JSON.parse(w.settings.get(serverAutoUpdateRoundSetting) ?? 'null');
  w.records = event => w.audits.filter(row => row[0] === event).map(row => row[2]);
  t.after(() => w.auto.close());
  w.make(); return w;
}
const brief = ({ state, version, at, reason, code, inUse }) => Object.fromEntries(Object.entries({ state, version, at, reason, code, inUse }).filter(([, value]) => value !== undefined));
const at = ms => new Date(start + ms).toISOString();

test('off unless turned on: nothing is asked and the feed is not read', async t => {
  const w = world(t, { settings: {} });
  await w.pass(2 * hour);
  assert.deepEqual(w.auto.view(), { protocol: 'server-auto-update-v1', enabled: false, state: 'off' });
  assert.deepEqual([w.asked.length, w.looks, w.audits.length, w.round()], [0, 0, 0, null]);
  // The same server with the switch on does ask.
  const other = world(t); await other.pass(10 * minute); assert.equal(other.asked.length, 1);
});

test('a release that has been out for 30 minutes is taken after 5 minutes without anybody connected', async t => {
  const w = world(t);
  assert.deepEqual(brief(await w.step()), { state: 'waiting', version: '1.3.0', inUse: false });
  await w.pass(4 * minute); assert.equal(w.asked.length, 0);
  assert.deepEqual(brief(await w.step(minute)), { state: 'updating', version: '1.3.0' });
  assert.deepEqual(w.asked, [{ releaseId: '130'.padEnd(64, '0'), fromVersion: '1.2.0' }]);
  assert.deepEqual(w.audits, [['server_auto_update_requested', 'server', '1.2.0>1.3.0']]);
  // While it runs nothing is asked again.
  await w.pass(10 * minute); assert.equal(w.asked.length, 1); assert.equal(w.auto.view().state, 'updating');
  // The new release reads how it went.
  w.back('1.3.0', { state: 'succeeded', operationId: w.operation, latest: { version: '1.3.0', releasedAt: at(-2 * hour) }, releaseId: id });
  assert.equal((await w.step()).state, 'current');
  assert.deepEqual(w.records('server_auto_updated'), ['1.2.0>1.3.0']); assert.equal(w.round().asked, null);
  await w.pass(3 * hour); assert.equal(w.asked.length, 1); assert.deepEqual(w.records('server_auto_updated'), ['1.2.0>1.3.0']);
});

test('a release younger than 30 minutes waits, by its own date or by the first look when that date is ahead', async t => {
  const w = world(t, { says: offer('1.3.0', start - 10 * minute) });
  await w.pass(6 * minute);
  assert.deepEqual(brief(w.auto.view()), { state: 'settling', version: '1.3.0', at: at(20 * minute) });
  await w.pass(13 * minute); assert.equal(w.asked.length, 0);
  await w.pass(minute); assert.equal(w.asked.length, 1);
  // Withdrawn within that time: it never came here.
  const gone = world(t, { says: offer('1.3.0', start - minute) });
  await gone.pass(20 * minute); gone.says = { ...gone.says, state: 'current', latest: { version: '1.2.0', releasedAt: at(-hour) } };
  await gone.pass(2 * hour); assert.equal(gone.asked.length, 0); assert.equal(gone.auto.view().state, 'current');
  const ahead = world(t, { says: offer('1.3.0', start + 300 * hour) });
  assert.deepEqual(brief(await ahead.step()), { state: 'settling', version: '1.3.0', at: at(30 * minute) });
  await ahead.pass(29 * minute); assert.equal(ahead.asked.length, 0);
  await ahead.pass(minute); assert.equal(ahead.asked.length, 1);
});

test('it waits for the last connection and 5 minutes more, but a release does not wait longer than a day', async t => {
  const w = world(t); w.used = true;
  await w.pass(3 * hour); assert.deepEqual(brief(w.auto.view()), { state: 'waiting', version: '1.3.0', inUse: true });
  w.used = false; await w.pass(3 * minute); w.used = true; await w.pass(minute); w.used = false;
  // The five minutes begin again with the last connection.
  await w.pass(4 * minute); assert.equal(w.asked.length, 0);
  assert.deepEqual(brief(w.auto.view()), { state: 'waiting', version: '1.3.0', inUse: false });
  await w.pass(minute); assert.equal(w.asked.length, 1);
  const always = world(t); always.used = true;
  await always.step(); await always.pass(24 * hour - minute); assert.equal(always.asked.length, 0);
  await always.pass(minute); assert.equal(always.asked.length, 1);
  // However many releases came out meanwhile: it is the server that has been behind for a day.
  const many = world(t); many.used = true; await many.step();
  for (const version of ['1.3.1', '1.3.2', '1.3.3', '1.3.4']) { await many.pass(5 * hour); many.says = { ...many.says, ...offer(version, many.wall) }; }
  many.make(); await many.pass(4 * hour - minute); assert.equal(many.asked.length, 0);
  await many.pass(minute); assert.deepEqual(many.asked.map(row => row.releaseId), ['134'.padEnd(64, '0')]);
  // One that was withdrawn has not waited.
  const gone = world(t); gone.used = true; await gone.pass(20 * hour); gone.says = { ...gone.says, state: 'current', latest: { version: '1.2.0', releasedAt: at(-hour) } };
  await gone.pass(hour); gone.says = { ...gone.says, ...offer('1.3.1', gone.wall - hour) };
  await gone.pass(23 * hour); assert.equal(gone.asked.length, 0); await gone.pass(2 * hour); assert.equal(gone.asked.length, 1);
});

test('what a restart would cut in the middle is always waited for', async t => {
  const w = world(t); w.busy = 'host_update';
  await w.pass(30 * hour); assert.deepEqual(brief(w.auto.view()), { state: 'busy', version: '1.3.0', reason: 'host_update' }); assert.equal(w.asked.length, 0);
  w.busy = null; await w.step(minute); assert.equal(w.asked.length, 1);
});

test('a release that did not stay is not asked for again; a newer one is, and so is the same one after off and on', async t => {
  const failed = async () => {
    const w = world(t); await w.pass(6 * minute); assert.equal(w.asked.length, 1);
    w.back('1.2.0', { ...offer(), state: 'rolled_back', errorCode: 'update_health_failed', operationId: w.operation });
    w.onCheck = () => { w.says = { ...w.says, ...offer(), operationId: undefined, errorCode: undefined }; };
    assert.deepEqual(brief(await w.step()), { state: 'stopped', version: '1.3.0', code: 'update_health_failed' });
    assert.deepEqual(w.records('server_auto_update_stopped'), ['1.3.0:update_health_failed']);
    return w;
  };
  const w = await failed();
  // Its end stays on the page for half an hour, then the feed is read again. Another process knows all of it.
  await w.pass(29 * minute); assert.equal(w.checks, 0); w.make(); await w.pass(minute); assert.equal(w.checks, 1);
  await w.pass(50 * hour); assert.equal(w.asked.length, 1); assert.deepEqual(brief(w.auto.view()), { state: 'stopped', version: '1.3.0', code: 'update_health_failed' });
  assert.deepEqual(w.records('server_auto_update_stopped').length, 1);
  w.says = { ...w.says, ...offer('1.3.1', w.wall - hour) };
  await w.pass(minute); assert.equal(w.asked.length, 2); assert.equal(w.asked[1].releaseId, '131'.padEnd(64, '0'));
  // Off and on is a person's word: its end leaves the page at once and the release is tried again.
  const again = await failed(); await again.pass(2 * minute);
  await again.auto.setEnabled(false, 'admin-1'); await again.pass(minute); assert.equal(again.checks, 0);
  await again.auto.setEnabled(true, 'admin-1'); assert.equal(again.checks, 1);
  await again.pass(5 * minute); assert.equal(again.asked.length, 2);
  assert.deepEqual(again.audits.filter(row => row[1] === 'admin-1').map(row => row[0]), ['server_auto_update_off', 'server_auto_update_on']);
});

test('one that stopped is still stopped when it is offered again after a release that was withdrawn', async t => {
  const w = world(t); await w.pass(6 * minute);
  w.back('1.2.0', { ...offer(), state: 'rolled_back', errorCode: 'update_health_failed', operationId: w.operation }); await w.step();
  w.says = { ...w.says, ...offer('1.3.1', w.wall), operationId: undefined, errorCode: undefined };
  assert.equal((await w.pass(10 * minute)).state, 'settling'); w.says = { ...w.says, ...offer() }; w.make();
  assert.deepEqual(brief(await w.pass(30 * hour)), { state: 'stopped', version: '1.3.0', code: 'update_health_failed' });
  assert.deepEqual([w.asked.length, w.records('server_auto_update_stopped').length], [1, 1]);
  // The time it rested was no wait for an idle moment: the next one gets its own day.
  w.used = true; w.says = { ...w.says, ...offer('1.3.2', w.wall - hour) };
  await w.pass(23 * hour); assert.equal(w.asked.length, 1); await w.pass(2 * hour); assert.equal(w.asked.length, 2);
});

test('a release that somebody took the server back from is not taken again', async t => {
  // Taken back at once, before the new release had its first look; after a while; the next day.
  for (const stay of [0, 10 * minute, 20 * hour]) {
    const w = world(t, { options: { firstMs: 2 * minute } }); await w.pass(8 * minute); assert.equal(w.asked.length, 1);
    w.back('1.3.0', { state: 'succeeded', operationId: w.operation, latest: { version: '1.3.0', releasedAt: at(-2 * hour) }, releaseId: id }); if (stay) await w.pass(stay);
    w.back('1.2.0', offer());
    assert.deepEqual(brief(await w.pass(3 * minute)), { state: 'stopped', version: '1.3.0', code: 'went_back' }, String(stay));
    await w.pass(30 * hour); w.make(); await w.pass(30 * hour);
    assert.equal(w.asked.length, 1, String(stay)); assert.deepEqual(w.records('server_auto_update_stopped'), ['1.3.0:went_back']);
    assert.deepEqual(w.records('server_auto_updated'), stay ? ['1.2.0>1.3.0'] : []);
    // The one after it is taken, and off and on is a person's word for this one.
    if (stay) { w.says = { ...w.says, ...offer('1.3.1', w.wall - hour) }; await w.pass(minute); assert.equal(w.asked.length, 2); assert.equal(w.asked[1].releaseId, '131'.padEnd(64, '0')); }
    else { await w.auto.setEnabled(false, 'admin-1'); await w.auto.setEnabled(true, 'admin-1'); await w.pass(6 * minute); assert.equal(w.asked.length, 2); assert.equal(w.asked[1].releaseId, '130'.padEnd(64, '0')); }
  }
  // An update by hand counts as well, and one between the two that never ran here does not come instead.
  const hand = world(t, { says: { currentVersion: '1.3.5', state: 'current', latest: { version: '1.3.5', releasedAt: at(-2 * hour) } } }); await hand.pass(minute);
  hand.back('1.2.0', offer('1.3.4')); await hand.pass(30 * hour); assert.equal(hand.asked.length, 0);
  assert.deepEqual(brief(hand.auto.view()), { state: 'stopped', version: '1.3.4', code: 'went_back' });
});

test('one that was not installed at all is tried three times, an hour apart', async t => {
  const w = world(t);
  const fail = () => { w.says = { ...w.says, state: 'failed', errorCode: 'update_download_failed', operationId: w.operation }; };
  w.onCheck = () => { w.says = { ...w.says, state: 'available', errorCode: undefined, operationId: undefined }; };
  await w.pass(6 * minute); assert.equal(w.asked.length, 1); fail();
  assert.deepEqual(brief(await w.step()), { state: 'retry', version: '1.3.0', at: new Date(w.wall + hour).toISOString() });
  await w.pass(59 * minute); assert.deepEqual([w.asked.length, w.checks], [1, 1]);
  await w.pass(minute); assert.equal(w.asked.length, 2); fail(); await w.step();
  // The wait is kept over a restart.
  w.make(); await w.pass(59 * minute); assert.equal(w.asked.length, 2);
  await w.pass(minute); assert.equal(w.asked.length, 3); assert.deepEqual(w.records('server_auto_update_stopped'), []);
  fail(); assert.deepEqual(brief(await w.step()), { state: 'stopped', version: '1.3.0', code: 'update_download_failed' });
  assert.deepEqual(w.records('server_auto_update_stopped'), ['1.3.0:update_download_failed']);
  await w.pass(50 * hour); assert.equal(w.asked.length, 3);
});

test('the native updater can fail before it names its operation: the release names that end', async t => {
  const w = world(t); await w.pass(6 * minute); assert.equal(w.asked.length, 1);
  w.says = { ...w.says, state: 'failed', errorCode: 'update_disk_space', operationId: undefined };
  assert.equal((await w.step()).state, 'retry');
  w.onCheck = () => { w.says = { ...w.says, state: 'available', errorCode: undefined }; };
  await w.pass(hour); assert.deepEqual([w.asked.length, w.checks], [2, 1]);
});

test('somebody\'s own failed update is left to them, but a release that did not stay is not tried after them', async t => {
  const w = world(t, { says: { ...offer(), state: 'failed', errorCode: 'update_download_failed', operationId: randomUUID() } });
  await w.pass(3 * hour); assert.deepEqual(brief(w.auto.view()), { state: 'person' }); assert.deepEqual([w.asked.length, w.checks], [0, 0]);
  w.says = { ...w.says, state: 'available', errorCode: undefined, operationId: undefined };
  await w.pass(minute); assert.equal(w.asked.length, 1);
  const back = world(t, { says: { ...offer(), state: 'rolled_back', errorCode: 'update_health_failed', operationId: randomUUID() } });
  assert.deepEqual(brief(await back.step()), { state: 'stopped', version: '1.3.0', code: 'update_health_failed' });
  back.says = { ...back.says, state: 'available', errorCode: undefined, operationId: undefined };
  await back.pass(30 * hour); assert.equal(back.asked.length, 0);
  // One that stays on the page is theirs for a day, over a restart as well; then the switch goes on.
  const day = world(t, { says: { ...offer(), state: 'failed', errorCode: 'update_interrupted', operationId: randomUUID() } }); day.onCheck = () => { day.says = { ...day.says, state: 'available', errorCode: undefined, operationId: undefined }; };
  await day.pass(12 * hour); day.make(); await day.pass(11 * hour); assert.deepEqual([day.auto.view().state, day.asked.length, day.checks], ['person', 0, 0]);
  await day.pass(2 * hour); assert.deepEqual([day.asked.length, day.checks], [1, 1]);
  // A read of the feed that a reboot cut off is nobody's: it is read again.
  const cut = world(t, { says: { ...offer(), state: 'failed', errorCode: 'update_interrupted' } }); cut.onCheck = () => { cut.says = { ...cut.says, state: 'available', errorCode: undefined }; };
  await cut.pass(8 * minute); assert.deepEqual([cut.checks, cut.asked.length], [1, 1]);
});

test('a request that nothing is known of any more counts as failed after 45 minutes; a small step of the clock does not end it', async t => {
  const w = world(t); await w.pass(6 * minute); assert.equal(w.asked.length, 1);
  w.back('1.2.0', offer());
  await w.pass(43 * minute); assert.equal(w.auto.view().state, 'updating');
  w.wall -= 4 * minute; await w.step(); assert.equal(w.auto.view().state, 'updating');
  await w.pass(4 * minute); assert.equal(w.auto.view().state, 'updating');
  await w.pass(minute); assert.equal(w.auto.view().state, 'retry'); assert.equal(w.round().tries, 1);
  const back = world(t); await back.pass(6 * minute); back.back('1.2.0', offer()); back.wall -= hour;
  assert.equal((await back.step()).state, 'retry');
});

test('a refusal because somebody was first, or because the offer changed, counts for nothing', async t => {
  const w = world(t); w.refuse = new HttpError(409, 'update_busy');
  await w.pass(5 * hour); assert.deepEqual([w.asked.length, w.round().tries, w.audits.length], [0, 0, 0]);
  w.refuse = new HttpError(503, 'server_update_unavailable'); await w.step(minute);
  assert.deepEqual([w.round().tries, w.auto.view().state], [1, 'retry']);
  w.refuse = null; await w.pass(hour); assert.equal(w.asked.length, 1);
});

test('what cannot be done or read is said, and nothing is asked', async t => {
  for (const [says, state] of [[{ ...offer(), applySupported: false }, 'unsupported'], [{ state: 'failed', errorCode: 'update_download_failed' }, 'unreadable'], [{ state: 'idle' }, 'starting'], [{ state: 'checking' }, 'starting'],
    [{ ...offer(), state: 'downloading', operationId: randomUUID() }, 'updating'], [{ ...offer(), state: 'current' }, 'current'], [{ ...offer('1.1.0') }, 'current'], [{ state: 'unheard_of' }, 'current'], [{ currentVersion: 'x' }, 'unreadable']]) {
    const w = world(t, { says }); await w.pass(2 * hour); assert.equal(w.auto.view().state, state, JSON.stringify(says)); assert.equal(w.asked.length, 0);
  }
  // A look that is still under way does not blank what the page says.
  const w = world(t); w.used = true; await w.pass(minute); w.says = { ...w.says, state: 'checking' }; assert.equal((await w.step(minute)).state, 'waiting');
  const throwing = world(t); throwing.auto.update.status = throwing.auto.update.discover = async () => { throw Error('away'); };
  await throwing.pass(hour); assert.equal(throwing.auto.view().state, 'unreadable'); assert.equal(throwing.asked.length, 0);
});

test('the switch: checked, recorded once, answered with where things stand; a damaged row is read as empty', async t => {
  const w = world(t, { settings: {}, options: { firstMs: hour } });
  for (const value of ['yes', 1, null, undefined]) await assert.rejects(w.auto.setEnabled(value, 'admin-1'), error => error.status === 400 && error.code === 'invalid_server_auto_update');
  assert.equal(w.settings.has(serverAutoUpdateSetting), false);
  await w.pass(10 * minute);
  const view = await w.auto.setEnabled(true, 'admin-1');
  assert.deepEqual({ ...brief(view), enabled: view.enabled }, { state: 'updating', version: '1.3.0', enabled: true }, 'nobody was connected for the ten minutes before: it goes at once');
  await w.auto.setEnabled(true, 'admin-1'); assert.deepEqual(w.audits.filter(row => row[1] === 'admin-1'), [['server_auto_update_on', 'admin-1', '']]);
  assert.deepEqual(await w.auto.setEnabled(false, 'admin-1'), { protocol: 'server-auto-update-v1', enabled: false, state: 'off' });
  for (const text of ['{', 'null', '[]', '7', '{"version":7}', '{"version":"1.3.0","since":"x","tries":-1,"retryAt":{},"asked":{"from":"1.2.0"},"ended":{"id":"' + 'x'.repeat(65) + '","until":1},"stopped":"<b>","ran":"new","behindAt":"x","left":{"1.3.0":"<b>","x":"update_failed"}}']) {
    const damaged = world(t, { settings: { ...on, [serverAutoUpdateRoundSetting]: text } });
    assert.deepEqual({ ...damaged.auto.round, version: null }, { version: null, since: null, tries: 0, retryAt: null, asked: null, ended: null, stopped: null, ran: '1.2.0', behindAt: null, left: {}, onAt: null }, text);
    await damaged.pass(6 * minute); assert.equal(damaged.asked.length, 1, text);
  }
  // It is about this process's own request: a backup does not carry it to another server.
  assert.ok(backupExcludedSettings.includes(serverAutoUpdateRoundSetting)); assert.ok(!backupExcludedSettings.includes(serverAutoUpdateSetting));
});

// The real Docker side: the request the helper takes, and what the next process reads of its end.
const keys = generateKeyPairSync('ed25519'), publicKey = keys.publicKey.export({ type: 'spki', format: 'pem' });
function docker(t, { latest = '1.2.107' } = {}) {
  const dir = temporaryDirectory(t, 'multitap-server-auto-'), state = join(dir, 'state'), request = join(dir, 'request');
  mkdirSync(state); mkdirSync(request); writeFileSync(join(state, 'helper.json'), JSON.stringify({ schema: 1, protocol: 'console-update-v1', commands: ['update'] }));
  const m = { now: start, latest, reads: 0, settings: new Map(Object.entries(on)), audits: [] };
  const release = version => ({ schema: 1, product: 'multitap-broker', version, platform: 'linux-x64-docker', releasedAt: new Date(start - 2 * hour).toISOString(), changelog: 'x', artifact: { path: `/downloads/Multitap-Server-${version}-linux-x64-docker.tar.gz`, sha256: 'b'.repeat(64), size: 1000 } });
  const store = { setting: key => m.settings.get(key), keepSetting: (key, value) => { m.settings.set(key, value); }, transaction: action => action(), audit: (event, actor, subject) => { m.audits.push([event, subject]); } };
  m.boot = version => {
    m.auto?.close();
    m.update = new DockerConsoleUpdate({ feed: 'https://example.org/feed.json', currentVersion: version, publicKey, consoleDir: dir.replaceAll('\\', '/'), now: () => m.now,
      fetcher: async () => { m.reads++; const value = release(m.latest); return new Response(JSON.stringify({ release: value, signature: sign(null, Buffer.from(JSON.stringify(value)), keys.privateKey).toString('base64') })); } });
    m.auto = new ServerAutoUpdate({ update: m.update, store, version, clock: () => m.now, now: () => m.now, tickMs: 24 * hour });
    return m;
  };
  m.pass = async ms => { for (let left = ms; left > 0; left -= minute) { m.now += minute; await m.auto.tick(); } return brief(m.auto.view()); };
  // The helper takes the request away and writes how it goes.
  m.take = () => { const path = join(request, 'update.json'); if (!existsSync(path)) return null; const value = JSON.parse(readFileSync(path, 'utf8')); rmSync(path); m.request = value; return value; };
  m.wait = async ms => { for (let left = ms; left > 0; left -= minute) { m.now += minute; await m.auto.tick(); const value = m.take(); if (value) return value; } return null; };
  m.say = (word, errorCode = null) => { const iso = new Date(m.now).toISOString().replace(/\.\d{3}Z$/, 'Z'); writeFileSync(join(state, 'update.json'), JSON.stringify({ schema: 1, operationId: m.request.operationId, fromVersion: m.request.fromVersion, toVersion: m.request.version, state: word, errorCode, startedAt: iso, updatedAt: iso })); };
  t.after(() => m.auto.close()); return m;
}

test('with the Docker helper: one request for the newest release, and the next process reads its end', async t => {
  const m = docker(t).boot('1.2.106');
  assert.equal(await m.wait(4 * minute), null);
  const request = await m.wait(minute); assert.deepEqual([request.version, request.fromVersion], ['1.2.107', '1.2.106']);
  assert.deepEqual(brief(m.auto.view()), { state: 'updating', version: '1.2.107' });
  m.say('downloading'); assert.equal(await m.wait(minute), null); assert.equal(m.auto.view().state, 'updating');
  m.say('succeeded'); m.boot('1.2.107');
  assert.deepEqual(await m.pass(3 * minute), { state: 'current' });
  assert.deepEqual(m.audits, [['server_auto_update_requested', '1.2.106>1.2.107'], ['server_auto_updated', '1.2.106>1.2.107']]);
  // The next release is seen without anybody looking, within half an hour of coming out.
  await m.pass(40 * minute); m.latest = '1.2.108'; const reads = m.reads;
  assert.equal((await m.wait(30 * minute))?.version, '1.2.108'); assert.equal(m.reads - reads, 1);
});

test('with the Docker helper: a release that was taken back is left alone, the one after it is not', async t => {
  const m = docker(t).boot('1.2.106'); assert.ok(await m.wait(6 * minute));
  m.say('rolled_back', 'update_health_failed'); m.boot('1.2.106');
  assert.deepEqual(await m.pass(3 * minute), { state: 'stopped', version: '1.2.107', code: 'update_health_failed' });
  assert.equal(await m.wait(5 * hour), null); assert.deepEqual(brief(m.auto.view()), { state: 'stopped', version: '1.2.107', code: 'update_health_failed' });
  m.latest = '1.2.108'; assert.equal((await m.wait(35 * minute))?.version, '1.2.108');
});

test('with the Docker helper: the end of the own request is read although 업데이트 확인 has put it away', async t => {
  const m = docker(t).boot('1.2.106'); assert.ok(await m.wait(6 * minute));
  m.say('rolled_back', 'update_health_failed'); m.boot('1.2.106'); m.update.check(); assert.notEqual(m.update.status().state, 'rolled_back');
  assert.deepEqual(await m.pass(3 * minute), { state: 'stopped', version: '1.2.107', code: 'update_health_failed' });
  assert.equal(await m.wait(5 * hour), null);
});

test('with the Docker helper: taken back together with the data of before the update, which knows nothing of it', async t => {
  // The switch's own update, and one somebody pressed: `multitap restore` of the copy made before it brings back these settings.
  for (const pressed of [false, true]) {
    const m = docker(t).boot('1.2.106'), before = new Map(m.settings);
    if (pressed) m.request = { operationId: randomUUID(), fromVersion: '1.2.106', version: '1.2.107' }; else { assert.ok(await m.wait(6 * minute)); before.set(serverAutoUpdateRoundSetting, m.settings.get(serverAutoUpdateRoundSetting)); }
    m.say('succeeded'); m.boot('1.2.107'); assert.deepEqual(await m.pass(10 * minute), { state: 'current' });
    m.settings = new Map(before); m.boot('1.2.106');
    assert.deepEqual(await m.pass(3 * minute), { state: 'stopped', version: '1.2.107', code: 'went_back' }, String(pressed));
    assert.equal(await m.wait(30 * hour), null); m.boot('1.2.106'); assert.equal(await m.wait(5 * hour), null);
    // Off and on takes it after all, and the next release is taken without that.
    if (pressed) { m.latest = '1.2.108'; assert.equal((await m.wait(35 * minute))?.version, '1.2.108'); }
    else { await m.auto.setEnabled(false, 'admin-1'); await m.auto.setEnabled(true, 'admin-1'); m.boot('1.2.106'); assert.equal((await m.wait(8 * minute))?.version, '1.2.107'); }
  }
});

test('with the Docker helper: an update that was cut off', async t => {
  // After its release had started: that one runs, nobody has to put anything away, and the next release is taken.
  const m = docker(t).boot('1.2.106'); assert.ok(await m.wait(6 * minute));
  m.say('health_check'); m.boot('1.2.107');
  assert.deepEqual(await m.pass(3 * minute), { state: 'updating' }); assert.equal(m.update.installing(), true);
  assert.deepEqual(await m.pass(20 * minute), { state: 'current' }); assert.equal(m.update.installing(), false);
  m.boot('1.2.107'); assert.deepEqual(await m.pass(5 * minute), { state: 'current' }); assert.deepEqual(m.audits.at(-1), ['server_auto_updated', '1.2.106>1.2.107']);
  m.latest = '1.2.108'; assert.equal((await m.wait(40 * minute))?.version, '1.2.108');
  // Before that: the own one is tried again an hour later. (The page says for 20 minutes that it is under way.)
  const own = docker(t).boot('1.2.106'); assert.ok(await own.wait(6 * minute));
  own.say('backing_up'); own.boot('1.2.106'); assert.equal((await own.pass(19 * minute)).state, 'updating');
  assert.equal((await own.pass(minute)).state, 'retry'); assert.equal(await own.wait(59 * minute), null); assert.equal((await own.wait(minute))?.version, '1.2.107');
  // Somebody's own is theirs for a day.
  const cut = docker(t).boot('1.2.106'); cut.request = { operationId: randomUUID(), fromVersion: '1.2.106', version: '1.2.107' }; cut.say('backing_up');
  assert.deepEqual(await cut.pass(25 * minute), { state: 'person' }); cut.boot('1.2.106'); assert.deepEqual(await cut.pass(23 * hour), { state: 'person' }); assert.equal(cut.take(), null);
  assert.equal((await cut.wait(2 * hour))?.version, '1.2.107');
});

test('with the Docker helper: a request nobody took is taken back and tried again an hour later', async t => {
  const m = docker(t).boot('1.2.106'); await m.pass(5 * minute);
  assert.equal((await m.pass(minute)).state, 'retry'); assert.equal(m.take(), null, 'it cannot start later on its own');
  assert.equal(await m.wait(59 * minute), null); assert.ok(await m.wait(minute));
});

// The real broker: the admin page's call, who may make it, and what counts as in use.
const origin = 'https://server-auto-update.invalid';
async function broker(t, { says = offer('99.0.0', Date.now() - 2 * hour), updater = true, options = {}, onboarded = true, accessClient = null } = {}) {
  const store = new Store(':memory:'), vault = new Vault(randomBytes(32)), tokens = {}, f = { store, asked: [], says: { feedConfigured: true, applySupported: true, currentVersion: '1.2.0', ...says } };
  for (const [name, role] of [['admin', 'admin'], ['alice', 'user']]) { store.addUser({ name, passwordHash: 'fixture', role }); tokens[name] = newToken(); store.createSession(store.findUser(name), tokenHash(tokens[name]), Date.now(), hour, 'admin'); }
  if (onboarded) { store.syncProxmox([{ vmid: 151, node: 'fixture', name: 'VM151', status: 'running', machineUuid: '00000000-1234-1234-1234-000000000151' }], 'fixture'); store.saveSetting('proxmox', vault.seal({ endpoint: 'https://pve.invalid', tokenId: 'fixture@pve!fixture', secret: 'fixture' }), 'fixture'); }
  const serverUpdate = { status: async () => ({ ...f.says }), discover: async () => ({ ...f.says }), check: async () => ({ accepted: true }),
    apply: async input => { f.asked.push(input); f.says = { ...f.says, state: 'verifying', operationId: randomUUID() }; return { accepted: true, operationId: f.says.operationId }; } };
  const server = await buildServer({ store, vault, publicOrigin: origin, accessClient, serverUpdate: updater ? serverUpdate : null, backupDir: temporaryDirectory(t, 'multitap-server-auto-backup-'), relayOptions: { authorizationMs: hour, heartbeatMs: hour }, serverAutoUpdateOptions: { tickMs: 20, firstMs: 0, checkMs: 0, idleMs: 0, ...options }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  // What a test put there itself is no real connection to end.
  t.after(async () => { server.relay.sessions.clear(); server.relay.console.grants.clear(); await new Promise(resolve => server.close(resolve)); store.close(); });
  const base = `http://127.0.0.1:${server.address().port}/api/v1/admin`;
  f.server = server; f.adminId = store.findUser('admin').id;
  f.call = async (method, path, body, { who = 'admin', csrf = true } = {}) => {
    const response = await fetch(base + path, { method, headers: { Cookie: '__Secure-multitap-admin=' + tokens[who], ...(method === 'GET' ? {} : { Origin: origin, 'Content-Type': 'application/json', ...(csrf ? { 'X-CSRF-Token': vault.csrf(tokens[who]) } : {}) }) }, body: body === undefined ? undefined : JSON.stringify(body) });
    return { status: response.status, body: await response.json() };
  };
  f.auto = async () => (await f.call('GET', '/server-info')).body.update.auto;
  f.until = async (state, label = state) => { for (let i = 0; i < 300; i++) { const value = await f.auto(); if (value.state === state) return value; await new Promise(resolve => setTimeout(resolve, 10)); } assert.fail('Timed out waiting for ' + label + ': ' + JSON.stringify(await f.auto())); };
  f.rest = () => new Promise(resolve => setTimeout(resolve, 150));
  return f;
}

test('the call of the admin page: an administrator\'s, off at first, recorded, and it asks for the update in the server\'s name', async t => {
  const f = await broker(t);
  assert.deepEqual(await f.auto(), { protocol: 'server-auto-update-v1', enabled: false, state: 'off' });
  await f.rest(); assert.equal(f.asked.length, 0);
  assert.equal((await f.call('PUT', '/server-update/auto', { enabled: true }, { csrf: false })).status, 403);
  assert.equal((await f.call('PUT', '/server-update/auto', { enabled: true }, { who: 'alice' })).status, 403);
  assert.equal((await f.call('POST', '/server-update/auto', { enabled: true })).status, 405);
  assert.equal((await f.call('PUT', '/server-update/auto', { enabled: 'yes' })).body.error.code, 'invalid_server_auto_update');
  assert.equal((await f.call('PUT', '/server-update/auto', { enabled: true, idleMs: 0 })).body.error.code, 'unexpected_field');
  assert.equal(f.store.setting(serverAutoUpdateSetting), undefined);
  const turned = await f.call('PUT', '/server-update/auto', { enabled: true });
  assert.equal(turned.status, 200); assert.deepEqual([turned.body.enabled, turned.body.protocol], [true, 'server-auto-update-v1']);
  assert.equal((await f.until('updating')).version, '99.0.0');
  assert.deepEqual(f.asked, [{ releaseId: '9900'.padEnd(64, '0'), fromVersion: '1.2.0' }]);
  assert.deepEqual(f.store.auditLog().filter(row => row.event.startsWith('server_auto')).map(row => [row.event, row.actor, row.subject]).reverse(), [['server_auto_update_on', f.adminId, ''], ['server_auto_update_requested', 'server', '1.2.0>99.0.0']]);
  assert.deepEqual((await f.call('PUT', '/server-update/auto', { enabled: false })).body, { protocol: 'server-auto-update-v1', enabled: false, state: 'off' });
});

test('a stream, a Console, a Host\'s installation, a power action, a backup and a change of the addresses each hold it back', async t => {
  const access = { busy: false }, f = await broker(t, { options: { idleMs: 1 }, accessClient: access }), { relay, backup } = f.server;
  const held = async reason => { for (let i = 0; i < 100 && (await f.auto()).reason !== reason; i++) await new Promise(resolve => setTimeout(resolve, 10)); assert.equal((await f.auto()).reason, reason); await f.rest(); assert.equal(f.asked.length, 0); };
  // Entries in the relay's own lists; they have no account behind them to look at again.
  relay.revalidate = () => {};
  relay.sessions.set('s', { id: 's', userId: 'u', desktopId: 'pve-151' });
  await f.call('PUT', '/server-update/auto', { enabled: true });
  assert.equal((await f.until('waiting')).inUse, true); await f.rest(); assert.equal(f.asked.length, 0);
  relay.sessions.delete('s'); relay.console.grants.set('g', { id: 'g', userId: 'u', desktopId: 'pve-151' });
  await f.rest(); assert.equal((await f.auto()).inUse, true);
  // One that has just ended counts for a minute.
  relay.console.grants.delete('g'); relay.activityAt = Date.now(); await f.rest(); assert.equal((await f.auto()).inUse, true); assert.equal(f.asked.length, 0);
  relay.hostUpdate.operations.set('pve-151', { id: 'o', desktopId: 'pve-151', status: 'installing', updatedAt: Date.now(), expiresAt: Date.now() + hour }); relay.activityAt = 0;
  assert.equal((await f.until('busy')).reason, 'host_update'); await f.rest(); assert.equal(f.asked.length, 0);
  backup.exporting = true; relay.hostUpdate.operations.clear(); await held('backup');
  f.store.db.prepare("INSERT INTO power_tasks(id,desktop_id,user_id,action,status,active,submitted_at,guard_until,config_stamp) VALUES('p','pve-151',?,'start','running',1,?,?,'x')").run(f.adminId, Date.now(), Date.now() + hour);
  backup.exporting = false; await held('power');
  // A local PC being started: only this process knows of it. An address that waits for its proof from outside. A Host
  // update that waits for its desktop, for an hour.
  relay.pcPower.operations.set('pc-1', { action: 'start', status: 'running', submittedAt: Date.now(), checkedAt: null }); f.store.db.prepare('UPDATE power_tasks SET active=0').run(); await held('power');
  access.busy = true; relay.pcPower.operations.clear(); await held('access');
  const waiting = { id: 'w', desktopId: 'pve-151', status: 'waiting', actor: 'x', source: 'admin', fromVersion: '1.0.0', targetVersion: '1.0.1', submittedAt: Date.now(), retryAt: Date.now() + hour };
  relay.hostUpdate.tick = () => {}; relay.hostUpdate.operations.set('pve-151', waiting); access.busy = false; await held('host_update');
  assert.equal(relay.hostAutoUpdate.hold(), false);
  // None of them for ever: a request to Proxmox that was never answered stays marked as under way.
  f.store.db.prepare('UPDATE power_tasks SET active=1,submitted_at=?').run(Date.now() - 16 * minute); waiting.submittedAt -= hour;
  await f.until('updating'); assert.equal(f.asked.length, 1);
  // While the update is under way no Host is given one of its own by the server.
  assert.equal(relay.hostAutoUpdate.hold(), true);
});

test('a server that is still being set up, and one without an updater, have no switch to turn', async t => {
  const f = await broker(t, { onboarded: false });
  assert.equal((await f.call('PUT', '/server-update/auto', { enabled: true })).status, 428); assert.equal(f.store.setting(serverAutoUpdateSetting), undefined);
  const none = await broker(t, { updater: false });
  assert.equal((await none.call('GET', '/server-info')).body.update.auto, undefined);
  assert.deepEqual([(await none.call('PUT', '/server-update/auto', { enabled: true })).status, (await none.call('PUT', '/server-update/auto', { enabled: true })).body.error.code], [503, 'server_update_unavailable']);
});
