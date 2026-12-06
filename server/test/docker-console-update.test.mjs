// console-update-v1 on the server's side (docker-update-check.mjs,
// DockerConsoleUpdate): a Docker server set up with the install command is
// updated from the admin console. The server only leaves a request file in its
// own folder and reads what the machine's helper writes; the helper itself is
// deploy/docker/multitap (docker-multitap-command.test.mjs runs the two together).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { generateKeyPairSync, sign } from 'node:crypto';
import { mkdirSync, writeFileSync, readFileSync, existsSync, readdirSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { DockerConsoleUpdate, DockerReleaseCheck, consoleUpdateDir, decodeConsoleOperation, selectServerUpdate } from '../src/docker-update-check.mjs';
import { configuration } from '../src/config.mjs';
import { temporaryDirectory } from './backup-fixture.mjs';

const keys = generateKeyPairSync('ed25519'), publicKey = keys.publicKey.export({ type: 'spki', format: 'pem' });
const feedUrl = 'https://github.com/fixture-owner/multitap/releases/latest/download/server-updates-docker.json';
const release = version => ({ schema: 1, product: 'multitap-broker', version, platform: 'linux-x64-docker', releasedAt: '2026-12-06T00:00:00.000Z', changelog: '서버 개선', artifact: { path: `/downloads/Multitap-Server-${version}-linux-x64-docker.tar.gz`, size: 4096, sha256: 'a'.repeat(64) } });
const envelope = value => ({ release: value, signature: sign(null, Buffer.from(JSON.stringify(value)), keys.privateKey).toString('base64') });
const helper = JSON.stringify({ schema: 1, protocol: 'console-update-v1', commands: ['update'] });
// The request the helper accepts, exactly (deploy/docker/multitap console_run).
const helperRequest = /^\{"schema":1,"operationId":"([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})","version":"([0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6})","fromVersion":"([0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6})"\}$/;

function machine(t, { current = '1.2.29', latest = '1.2.30', installed = true } = {}) {
  const dir = temporaryDirectory(t, 'multitap-console-update-');
  mkdirSync(join(dir, 'request')); mkdirSync(join(dir, 'state'));
  if (installed) writeFileSync(join(dir, 'state', 'helper.json'), helper + '\n');
  let now = Date.parse('2026-12-06T13:00:00.000Z');
  const make = (version = current) => new DockerConsoleUpdate({ feed: feedUrl, currentVersion: version, publicKey, consoleDir: dir.replaceAll('\\', '/'), now: () => now, fetcher: async () => new Response(JSON.stringify(envelope(release(latest)))) });
  const iso = (ms = now) => new Date(ms).toISOString().replace(/\.\d{3}Z$/, 'Z');
  // What the helper writes, as console_state does.
  const write = (fields) => writeFileSync(join(dir, 'state', 'update.json'), JSON.stringify({ schema: 1, operationId: '', fromVersion: current, toVersion: latest, state: 'verifying', errorCode: null, startedAt: iso(), updatedAt: iso(), ...fields }) + '\n');
  const request = () => { const path = join(dir, 'request', 'update.json'); return existsSync(path) ? readFileSync(path, 'utf8') : null; };
  return { dir, make, write, request, iso, advance: ms => { now += ms; }, now: () => now };
}

test('without the helper the server keeps the read-only check with its commands', async t => {
  for (const [why, setup] of [['no helper.json', m => rmSync(join(m.dir, 'state', 'helper.json'))], ['another protocol', m => writeFileSync(join(m.dir, 'state', 'helper.json'), JSON.stringify({ schema: 1, protocol: 'console-update-v2', commands: ['update'] }))],
    ['no request folder', m => rmSync(join(m.dir, 'request'), { recursive: true })], ['not JSON', m => writeFileSync(join(m.dir, 'state', 'helper.json'), 'yes')]]) {
    const m = machine(t); setup(m);
    const update = m.make(), status = await update.discover();
    assert.equal(status.state, 'available', why); assert.equal(status.applySupported, false, why); assert.equal(status.channel, 'docker-release-feed', why); assert.equal(status.manual.version, '1.2.30', why);
    assert.throws(() => update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }), error => error.status === 409 && error.code === 'update_manual_docker', why);
    assert.equal(m.request(), null, why);
  }
});

test('with the helper the console applies: one request in the form the helper reads, then the helper\'s states', async t => {
  const m = machine(t), update = m.make(), status = await update.discover();
  assert.equal(status.state, 'available'); assert.equal(status.applySupported, true); assert.equal(status.channel, 'docker-console-update'); assert.equal(status.manual, undefined);
  // The console names the release it saw and the release running now; anything else is refused before a file is written.
  for (const [input, code] of [[{ releaseId: 'f'.repeat(64), fromVersion: '1.2.29' }, 'update_check_required'], [{ releaseId: status.releaseId, fromVersion: '1.2.28' }, 'update_version_changed']])
    assert.throws(() => update.apply(input), error => error.status === 409 && error.code === code, code);
  assert.equal(m.request(), null);
  const accepted = update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' });
  assert.equal(accepted.accepted, true);
  const text = m.request(), match = text.trimEnd().match(helperRequest);
  assert.ok(match, text); assert.equal(match[1], accepted.operationId); assert.equal(match[2], '1.2.30'); assert.equal(match[3], '1.2.29');
  assert.deepEqual(readdirSync(join(m.dir, 'request')), ['update.json'], 'no temporary file left beside it');
  // Until the helper takes it, the console shows the update as begun, and a second one is refused.
  assert.equal(update.status().state, 'verifying');
  assert.throws(() => update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }), error => error.status === 409 && error.code === 'update_busy');
  for (const state of ['verifying', 'downloading', 'backing_up', 'applying', 'restarting', 'health_check']) {
    m.write({ operationId: accepted.operationId, state }); m.advance(1000);
    const now = update.status(); assert.equal(now.state, state); assert.equal(now.operationId, accepted.operationId); assert.equal(now.applySupported, true);
  }
  // The new release starts and reads the end of its own update.
  m.write({ operationId: accepted.operationId, state: 'succeeded' });
  const next = m.make('1.2.30'), after = await next.discover();
  assert.equal(after.state, 'succeeded'); assert.equal(after.operationId, accepted.operationId);
  // Later the ordinary answer comes back.
  m.advance(31 * 60 * 1000);
  assert.equal(next.status().state, 'current');
  // The release before it, were it to run again, would not take that success as its own.
  m.advance(-31 * 60 * 1000); assert.equal(m.make('1.2.29').status().state, 'idle');
});

test('an update that went back says why, and 업데이트 확인 puts it away so the release can be tried again', async t => {
  const m = machine(t), update = m.make(), status = await update.discover();
  const { operationId } = update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' });
  m.write({ operationId, state: 'rolled_back', errorCode: 'update_health_failed' });
  // The release that came back is a new process: it reads why.
  const back = m.make(); await back.discover();
  const shown = back.status();
  assert.equal(shown.state, 'rolled_back'); assert.equal(shown.errorCode, 'update_health_failed'); assert.equal(shown.operationId, operationId); assert.equal(shown.latest.version, '1.2.30');
  assert.throws(() => back.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }), error => error.code === 'update_check_required', 'not while the failure is shown');
  back.check(); m.advance(11000); await back.discover();
  assert.equal(back.status().state, 'available');
  assert.equal(back.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }).accepted, true);
  // A request the helper refused (failed with the release running) reads the same way.
  for (const code of ['update_version_changed', 'update_download_failed', 'update_backup_failed']) {
    const n = machine(t), u = n.make(), s = await u.discover(), op = u.apply({ releaseId: s.releaseId, fromVersion: '1.2.29' }).operationId;
    n.write({ operationId: op, state: 'failed', errorCode: code });
    assert.deepEqual([u.status().state, u.status().errorCode], ['failed', code]);
  }
});

test('a request nobody takes is taken back and said; a state that stopped moving is an update that was cut off', async t => {
  const m = machine(t), update = m.make(), status = await update.discover();
  const first = update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' });
  m.advance(29000); assert.equal(update.status().state, 'verifying');
  m.advance(2000);
  const lost = update.status();
  assert.deepEqual([lost.state, lost.errorCode, lost.operationId], ['failed', 'update_helper_unavailable', first.operationId]);
  assert.equal(m.request(), null, 'the request cannot start later on its own');
  update.check(); m.advance(11000); await update.discover();
  assert.equal(update.status().state, 'available');
  // The helper took a request and its machine went down in the middle.
  const second = update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' });
  m.write({ operationId: second.operationId, state: 'backing_up' });
  m.advance(19 * 60 * 1000); assert.equal(update.status().state, 'backing_up');
  m.advance(2 * 60 * 1000);
  const cut = update.status();
  assert.deepEqual([cut.state, cut.errorCode], ['failed', 'update_interrupted']);
  assert.throws(() => update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }), error => error.code === 'update_check_required');
  update.check(); m.advance(11000); await update.discover();
  assert.equal(update.apply({ releaseId: status.releaseId, fromVersion: '1.2.29' }).accepted, true, 'a cut-off state does not block the next try');
});

test('only what the helper writes in its exact form is read', () => {
  const good = { schema: 1, operationId: '6f1d3c2a-1b2c-4d5e-8f90-123456789abc', fromVersion: '1.2.29', toVersion: '1.2.30', state: 'downloading', errorCode: null, startedAt: '2026-12-06T13:00:00Z', updatedAt: '2026-12-06T13:00:05Z' };
  assert.deepEqual(decodeConsoleOperation(JSON.stringify(good)), good);
  assert.ok(decodeConsoleOperation(JSON.stringify({ ...good, operationId: '', fromVersion: '', toVersion: '', state: 'failed', errorCode: 'update_command_invalid' })), 'a refused request has no operation');
  for (const [why, value] of [['extra field', { ...good, log: 'x' }], ['schema', { ...good, schema: 2 }], ['state', { ...good, state: 'deleting' }], ['operation', { ...good, operationId: '../x' }],
    ['version', { ...good, toVersion: '1.2' }], ['code', { ...good, errorCode: 'rm -rf' }], ['time', { ...good, updatedAt: 'yesterday' }], ['milliseconds', { ...good, updatedAt: '2026-12-06T13:00:05.000Z' }]])
    assert.equal(decodeConsoleOperation(JSON.stringify(value)), null, why);
  assert.equal(decodeConsoleOperation('not json'), null);
});

test('the folder setting: only a plain absolute path, and only a Docker install gets the console update', () => {
  assert.equal(consoleUpdateDir(undefined), null); assert.equal(consoleUpdateDir(''), null);
  assert.equal(consoleUpdateDir('/run/multitap-console'), '/run/multitap-console');
  for (const bad of ['run/multitap-console', '/run/../etc', '/run/multitap console', '/run/$(x)']) assert.throws(() => consoleUpdateDir(bad), /invalid_console_update_dir/, bad);
  assert.equal(configuration({ MULTITAP_DEPLOYMENT_KIND: 'docker', MULTITAP_CONSOLE_UPDATE_DIR: '/run/multitap-console' }).consoleUpdateDir, '/run/multitap-console');
  assert.equal(configuration({ MULTITAP_DEPLOYMENT_KIND: 'systemd', MULTITAP_CONSOLE_UPDATE_DIR: '/run/multitap-console' }).consoleUpdateDir, null);
  const feed = 'https://mirror.example.com/feed.json';
  assert.ok(selectServerUpdate({ deploymentKind: 'docker', updateSocket: null, dockerUpdateFeed: feed, consoleUpdateDir: '/run/multitap-console' }, '1.2.29') instanceof DockerConsoleUpdate);
  const plain = selectServerUpdate({ deploymentKind: 'docker', updateSocket: null, dockerUpdateFeed: feed, consoleUpdateDir: null }, '1.2.29');
  assert.ok(plain instanceof DockerReleaseCheck); assert.equal(plain instanceof DockerConsoleUpdate, false);
  // No outbound check (feed off): no update at all, as before.
  assert.equal(selectServerUpdate({ deploymentKind: 'docker', updateSocket: null, dockerUpdateFeed: null, consoleUpdateDir: '/run/multitap-console' }, '1.2.29'), null);
});

test('compose.yaml mounts the two folders and names them to the server; the standalone HTTPS file has no helper', () => {
  const read = name => readFileSync(new URL('../../' + name, import.meta.url), 'utf8').replaceAll('\r\n', '\n');
  const compose = read('compose.yaml'), direct = read('compose.direct-https.yaml');
  assert.ok(compose.includes('      MULTITAP_CONSOLE_UPDATE_DIR: /run/multitap-console\n'));
  // The request folder is the server's to write; the state folder only root's, read-only in the container.
  assert.ok(compose.includes('      - ./console/request:/run/multitap-console/request\n'));
  assert.ok(compose.includes('      - ./console/state:/run/multitap-console/state:ro\n'));
  assert.doesNotMatch(compose, /docker\.sock|privileged|network_mode: host/);
  assert.doesNotMatch(direct, /MULTITAP_CONSOLE_UPDATE_DIR|\.\/console\//);
});
