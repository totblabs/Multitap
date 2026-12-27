// console-update-v1 on the machine's side: the helper of the `multitap`
// command (deploy/docker/multitap, "the admin console's server update and
// restore") on the machine of docker-command-fixture.mjs, and the server's side
// (DockerConsoleUpdate) on the same folders: the console's request is taken by
// `multitap console-run`, the update runs as `multitap update` does, and the
// server reads how it ended. What this cannot show is real Docker and systemd:
// that the path unit starts the service, and the container's own view of the
// two mounted folders. The restore has its own tests (docker-console-restore.test.mjs).
// Needs bash (Git Bash on Windows); skipped without it.
import test from 'node:test';
import assert from 'node:assert/strict';
import { writeFileSync, readFileSync, existsSync, readdirSync } from 'node:fs';
import { join } from 'node:path';
import { generateKeyPairSync, sign } from 'node:crypto';
import { VERSION } from '../src/restore-cli.mjs';
import { DockerConsoleUpdate } from '../src/docker-update-check.mjs';
import { bash, commandMachine, posix, script } from './docker-command-fixture.mjs';

const skip = !bash && 'no bash';
const seeded = ['MULTITAP_SERVER_ADDRESS=192.0.2.20', 'MULTITAP_PUBLISH_PORT=0.0.0.0:18480', 'MULTITAP_PUBLIC_ORIGIN=', 'MULTITAP_HTTP_ORIGIN=http://192.0.2.20:18480', 'MULTITAP_ALLOW_INSECURE_HTTP=1'];
const keys = generateKeyPairSync('ed25519'), publicKey = keys.publicKey.export({ type: 'spki', format: 'pem' });
const release = version => ({ schema: 1, product: 'multitap-broker', version, platform: 'linux-x64-docker', releasedAt: '2026-12-06T00:00:00.000Z', changelog: '서버 개선', artifact: { path: `/downloads/Multitap-Server-${version}-linux-x64-docker.tar.gz`, size: 4096, sha256: 'a'.repeat(64) } });
const feed = version => { const value = release(version); return JSON.stringify({ release: value, signature: sign(null, Buffer.from(JSON.stringify(value)), keys.privateKey).toString('base64') }); };

// A machine whose helper is set up, and the server's side on its folders.
function helperMachine(t, { latest = '9.9.9' } = {}) {
  const m = commandMachine(t, { version: VERSION, env: seeded, prefix: 'multitap-console-helper-' });
  const installed = m.run(['console-helper']);
  assert.equal(installed.status, 0, installed.out);
  const console = join(m.opt, 'console');
  const server = (version = VERSION) => new DockerConsoleUpdate({ feed: 'https://github.com/fixture/multitap/releases/latest/download/server-updates-docker.json', currentVersion: version, publicKey, consoleDir: console, fetcher: async () => new Response(feed(latest)) });
  const state = () => { const path = join(console, 'state', 'update.json'); return existsSync(path) ? JSON.parse(readFileSync(path, 'utf8')) : null; };
  const request = body => writeFileSync(join(console, 'request', 'update.json'), body);
  return { ...m, console, installed, server, state, request };
}

test('the helper is set up once: two units, the shared folders, and the file that tells the server; status and update keep it', { skip }, t => {
  const m = commandMachine(t, { version: VERSION, env: seeded, prefix: 'multitap-console-helper-' });
  const first = m.run(['status']);
  assert.equal(first.status, 0, first.out);
  assert.match(first.out, /The server can now be updated, and a backup restored, from the admin console as well\./);
  const path = readFileSync(join(m.units, 'multitap-console.path'), 'utf8'), service = readFileSync(join(m.units, 'multitap-console.service'), 'utf8');
  // The folder as the command's shell names it (Git Bash on Windows: /c/...).
  const posixOpt = posix(m.opt);
  assert.match(path, /^# Multitap: the admin console's server update/); for (const waits of ['request/update.json', 'request/restore.json', 'restoring']) assert.ok(path.includes(`PathExists=${posixOpt}/console/${waits}\n`), path);
  assert.match(path, /^Unit=multitap-console\.service$/m); assert.match(path, /^WantedBy=multi-user\.target$/m);
  // Exactly the command's own update and restore, nothing the server can name.
  assert.match(service, /^Type=oneshot$/m); assert.match(service, /^ExecStart=\/usr\/local\/bin\/multitap console-run$/m); assert.ok(service.includes(`Environment=MULTITAP_DIR=${posixOpt}\n`)); assert.match(service, /^TimeoutStartSec=30min$/m);
  assert.doesNotMatch(service, /ExecStart=.*(update|restore|sh -c|\$)/);
  assert.match(first.systemctl, /^daemon-reload$/m); assert.match(first.systemctl, /^enable --now multitap-console\.path$/m);
  assert.deepEqual(JSON.parse(readFileSync(join(m.opt, 'console', 'state', 'helper.json'), 'utf8')), { schema: 1, protocol: 'console-update-v1', commands: ['update', 'restore'] });
  assert.deepEqual(readdirSync(join(m.opt, 'console')).sort(), ['request', 'state']);
  // Again: nothing new to say and nothing to reload.
  const again = m.run(['status']);
  assert.doesNotMatch(again.out, /can now be updated/); assert.doesNotMatch(again.systemctl.slice(first.systemctl.length), /daemon-reload/);
  // A unit that cannot be turned on: the server is not told that something waits.
  const n = commandMachine(t, { version: VERSION, env: seeded, prefix: 'multitap-console-helper-' });
  writeFileSync(join(n.root, 'bin', 'systemctl'), '#!/usr/bin/env bash\nprintf \'%s\\n\' "$*" >> "$FAKE_ROOT/systemctl-calls"\ncase "$1" in enable) exit 1 ;; esac\n');
  const refused = n.run(['status']);
  assert.equal(refused.status, 0, refused.out); assert.match(refused.out, /Could not turn on the helper that updates the server and restores a backup from the admin console\. Use multitap update and multitap restore\./);
  assert.equal(existsSync(join(n.opt, 'console', 'state', 'helper.json')), false);
});

test('the console\'s request runs the update as multitap update does, and the new release reads that it succeeded', { skip }, async t => {
  const m = helperMachine(t);
  const before = m.server(), offered = await before.discover();
  assert.equal(offered.state, 'available'); assert.equal(offered.applySupported, true); assert.equal(offered.channel, 'docker-console-update');
  const { operationId } = before.apply({ releaseId: offered.releaseId, fromVersion: VERSION });
  const ran = m.run(['console-run'], { FAKE_LATEST: '9.9.9' });
  assert.equal(ran.status, 0, ran.out);
  assert.equal(existsSync(join(m.console, 'request', 'update.json')), false, 'the request is taken');
  assert.equal(m.dotenv().MULTITAP_VERSION, '9.9.9'); assert.equal(m.read('container-version').trim(), '9.9.9'); assert.equal(ran.state, 'running');
  const end = m.state();
  assert.deepEqual([end.operationId, end.fromVersion, end.toVersion, end.state, end.errorCode], [operationId, VERSION, '9.9.9', 'succeeded', null]);
  // A copy first, as on the command line; what the update printed stays on the machine.
  assert.equal(m.backups().filter(name => name.endsWith('-before-update.tar.gz')).length, 1);
  const log = readFileSync(join(m.console, 'last-update.log'), 'utf8');
  for (const step of ['1/5 Downloading the new version', '2/5 Preparing the new version (the server keeps running)', '3/5 Backing up the data (the server stops for a moment)', '4/5 Starting the new version', '5/5 Waiting for the new version']) assert.ok(log.includes(step), step);
  assert.match(log, /Updated to 9\.9\.9\. Your data is unchanged\./);
  assert.match(ran.curl, /https:\/\/github\.com\/totblabs\/Multitap\/releases\/latest/, 'the newest release is asked of GitHub, not of the server');
  // The new release reads the end of its own update; the same request again changes nothing.
  const after = m.server('9.9.9'); await after.discover();
  assert.deepEqual([after.status().state, after.status().operationId], ['succeeded', operationId]);
  m.request(JSON.stringify({ schema: 1, operationId, version: '9.9.9', fromVersion: VERSION }) + '\n');
  const repeated = m.run(['console-run'], { FAKE_LATEST: '9.9.9' });
  assert.equal(repeated.status, 0); assert.deepEqual([m.state().state, m.state().errorCode], ['failed', 'update_version_changed']);
  assert.equal(repeated.calls.split('\n').filter(line => /^(compose up|start )/.test(line)).length, ran.calls.split('\n').filter(line => /^(compose up|start )/.test(line)).length, 'no second start');
});

test('a request the helper must not do changes nothing on the machine and says why', { skip }, t => {
  const m = helperMachine(t), id = '6f1d3c2a-1b2c-4d5e-8f90-123456789abc';
  const body = (fields = {}) => JSON.stringify({ schema: 1, operationId: id, version: '9.9.9', fromVersion: VERSION, ...fields }) + '\n';
  const cases = [
    ['not a request', 'rm -rf /', {}, 'update_command_invalid'],
    ['an extra field', JSON.stringify({ schema: 1, operationId: id, version: '9.9.9', fromVersion: VERSION, image: 'evil/broker' }), {}, 'update_command_invalid'],
    ['a version with more in it', body({ version: '9.9.9;reboot' }), {}, 'update_command_invalid'],
    ['made by another release', body({ fromVersion: '0.0.1' }), {}, 'update_version_changed'],
    ['an older release', body({ version: '0.0.1' }), { FAKE_LATEST: '0.0.1' }, 'update_version_invalid'],
    ['the release running now', body({ version: VERSION }), { FAKE_LATEST: VERSION }, 'update_version_invalid'],
    ['not the newest public release', body({ version: '9.9.8' }), { FAKE_LATEST: '9.9.9' }, 'update_version_changed'],
    ['the newest release cannot be asked', body(), {}, 'update_download_failed'],
  ];
  for (const [why, text, extra, code] of cases) {
    m.request(text);
    const calls = m.read('calls'), result = m.run(['console-run'], extra);
    assert.equal(result.status, 0, why + '\n' + result.out);
    assert.deepEqual([m.state().state, m.state().errorCode], ['failed', code], why);
    assert.equal(m.state().operationId, code === 'update_command_invalid' ? '' : id, why);
    assert.equal(existsSync(join(m.console, 'request', 'update.json')), false, why + ': the request is removed');
    assert.equal(m.dotenv().MULTITAP_VERSION, VERSION, why); assert.equal(m.read('container-version').trim(), VERSION, why);
    assert.doesNotMatch(m.read('calls').slice(calls.length), /^(compose (up|stop)|pull|run |start )/m, why + ': nothing started, stopped or pulled');
  }
  // A stopped server is not updated from a request either.
  writeFileSync(join(m.fake, 'state'), 'stopped\n'); m.request(body());
  m.run(['console-run'], { FAKE_LATEST: '9.9.9' });
  assert.deepEqual([m.state().state, m.state().errorCode], ['failed', 'update_version_changed']); assert.equal(m.read('state').trim(), 'stopped');
  // No request: nothing at all.
  const before = m.state(), idle = m.run(['console-run']);
  assert.equal(idle.status, 0); assert.deepEqual(m.state(), before);
});

test('the helper after an update is the new release\'s own: its command sets it up, and this one only where that cannot', { skip }, t => {
  // The command where an install has it, in the test's folder.
  const update = (own, extra = {}) => {
    const m = commandMachine(t, { version: VERSION, env: seeded, prefix: 'multitap-console-helper-' }), bin = join(m.root, 'bin'), copy = join(m.root, 'multitap');
    writeFileSync(copy, readFileSync(script, 'utf8').replaceAll('\r\n', '\n').replaceAll('/usr/local/bin/multitap', posix(join(bin, 'multitap'))));
    // What the new release publishes: its compose.yaml, and its command.
    writeFileSync(join(m.fake, 'compose.yaml'), 'name: multitap\n'); if (own !== null) writeFileSync(join(m.fake, 'multitap'), own);
    const result = m.run(['update', '9.9.9'], { SCRIPT: posix(copy), MULTITAP_LOCAL: '', FAKE_RELEASE_FILES: '1', ...extra });
    assert.equal(result.status, 0, result.out); assert.equal(m.dotenv().MULTITAP_VERSION, '9.9.9');
    const helper = join(m.opt, 'console', 'state', 'helper.json');
    return { asked: m.read('asked'), helper: existsSync(helper) ? readFileSync(helper, 'utf8').trim() : null, systemctl: result.systemctl };
  };
  const mine = '{"schema":1,"protocol":"console-update-v1","commands":["update","restore"]}';
  // The new command writes what it can do; nothing of the old one's writes over it.
  const next = update('#!/usr/bin/env bash\nprintf \'%s %s\\n\' "$*" "$MULTITAP_DIR" >> "$FAKE_ROOT/asked"\nmkdir -p "$MULTITAP_DIR/console/state"\necho next > "$MULTITAP_DIR/console/state/helper.json"\n');
  assert.match(next.asked, /^console-helper \S*\/opt\n$/); assert.equal(next.helper, 'next'); assert.equal(next.systemctl, '');
  // A command that does not know it (a release from before the helper), and none at all.
  const old = update('#!/usr/bin/env bash\nprintf \'%s\\n\' "$*" >> "$FAKE_ROOT/asked"\nexit 1\n');
  assert.equal(old.asked, 'console-helper\n'); assert.equal(old.helper, mine); assert.match(old.systemctl, /^enable --now multitap-console\.path$/m);
  const none = update(null);
  assert.equal(none.asked, ''); assert.equal(none.helper, mine);
});

test('an update that does not finish: the image that cannot be had, and the release that does not answer, each end with the server running', { skip }, async t => {
  const m = helperMachine(t);
  const server = m.server(), offered = await server.discover();
  let { operationId } = server.apply({ releaseId: offered.releaseId, fromVersion: VERSION });
  const pulled = m.run(['console-run'], { FAKE_LATEST: '9.9.9', FAKE_NO_IMAGE: '1', FAKE_PULL_FAIL: '1' });
  assert.equal(pulled.status, 0, pulled.out);
  assert.deepEqual([m.state().operationId, m.state().state, m.state().errorCode], [operationId, 'failed', 'update_download_failed']);
  assert.equal(m.read('state').trim(), 'running'); assert.equal(m.read('container-version').trim(), VERSION); assert.deepEqual(m.backups(), [], 'stopped before the copy');
  assert.deepEqual([server.status().state, server.status().errorCode], ['failed', 'update_download_failed']);

  server.check(); await new Promise(resolve => setTimeout(resolve, 20)); await server.discover();
  ({ operationId } = server.apply({ releaseId: offered.releaseId, fromVersion: VERSION }));
  const broken = m.run(['console-run'], { FAKE_LATEST: '9.9.9', FAKE_BROKEN_RELEASE: '9.9.9' });
  assert.equal(broken.status, 0, broken.out);
  assert.deepEqual([m.state().operationId, m.state().state, m.state().errorCode], [operationId, 'rolled_back', 'update_health_failed']);
  assert.equal(m.dotenv().MULTITAP_VERSION, VERSION); assert.equal(m.read('container-version').trim(), VERSION); assert.equal(m.read('state').trim(), 'running');
  assert.match(readFileSync(join(m.console, 'last-update.log'), 'utf8'), /9\.9\.9 did not start\. Went back to [0-9.]+ and the server is running again\./);
  // The release that came back is a new process: it reads why.
  const back = m.server(); await back.discover();
  assert.deepEqual([back.status().state, back.status().errorCode, back.status().operationId], ['rolled_back', 'update_health_failed', operationId]);
});
