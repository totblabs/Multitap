// `multitap update` (deploy/docker/multitap) on the machine of
// docker-command-fixture.mjs: what it does while the server still runs, what it
// leaves for the time in which nobody can connect, and that each failure ends
// with a server that runs. How long that time is on real Docker is measured by
// tools/oss/console-update-test.sh.
// Needs bash (Git Bash on Windows); skipped without it.
import test from 'node:test';
import assert from 'node:assert/strict';
import { writeFileSync, readFileSync, existsSync, mkdirSync, utimesSync } from 'node:fs';
import { spawn, spawnSync } from 'node:child_process';
import { join } from 'node:path';
import { gunzipSync } from 'node:zlib';
import { VERSION } from '../src/restore-cli.mjs';
import { bash, commandMachine, noUmask, modes } from './docker-command-fixture.mjs';

const skip = !bash && 'no bash';
const env = ['MULTITAP_SERVER_ADDRESS=192.0.2.20', 'MULTITAP_PUBLISH_PORT=0.0.0.0:18480', 'MULTITAP_HTTP_ORIGIN=http://192.0.2.20:18480', 'MULTITAP_ALLOW_INSECURE_HTTP=1'];
const machine = t => {
  const m = commandMachine(t, { version: VERSION, env, prefix: 'multitap-update-order-' });
  mkdirSync(join(m.volume, 'downloads')); writeFileSync(join(m.volume, 'broker.sqlite'), 'accounts'); writeFileSync(join(m.volume, 'downloads', 'releases.json'), '[]'); writeFileSync(join(m.volume, 'downloads', 'Multitap-1.0.0-windows-x64.exe'), 'MZ');
  // records-file-v1: what the apps and Hosts report, in a file of its own beside the database.
  writeFileSync(join(m.volume, 'records.sqlite'), 'records'); writeFileSync(join(m.volume, 'records.sqlite-wal'), 'their log');
  return m;
};
const files = m => ['.env', 'compose.yaml'].map(name => readFileSync(join(m.opt, name), 'utf8'));
const lines = text => text.split('\n').filter(Boolean);
const position = (calls, pattern) => { const at = lines(calls).findIndex(line => pattern.test(line)); assert.ok(at >= 0, pattern + ' in\n' + calls); return at; };

test('everything but the copy and the start happens beside the running server; the copy is of a server that has stopped', { skip }, t => {
  const m = machine(t);
  writeFileSync(join(m.fake, 'release-compose.yaml'), 'name: multitap\n# of 9.9.9\n');
  const updated = m.run(['update', '9.9.9'], { MULTITAP_LOCAL: '' });
  assert.equal(updated.status, 0, updated.out); assert.equal(updated.state, 'running'); assert.equal(m.read('container-version').trim(), '9.9.9');
  assert.deepEqual(lines(m.read('staged')), ['9.9.9 beside running ' + VERSION], 'the new release puts its installers in while the old one runs');
  assert.deepEqual(lines(m.read('copied')), ['created'], 'the old container is gone and the new one has not started');
  // The new container is made once everything else is ready; after it only the copy, which was waiting, and the start.
  const made = position(updated.calls, /^compose up --no-start --quiet-pull broker$/), started = position(updated.calls, /^start multitap-broker-1$/);
  for (const ready of [/ stage \/opt\/multitap-release-bundle /, /access-cli\.mjs show/, /^\s*copy \/out\/multitap-data-/]) assert.ok(position(updated.calls, ready) < made, String(ready));
  assert.deepEqual(lines(updated.calls).slice(made + 1, started), ['inspect -f {{.State.Running}} multitap-broker-1'], updated.calls);
  assert.doesNotMatch(updated.calls, /^compose (stop|start|restart|up -d)/m);
  assert.match(updated.curl, /--connect-timeout 10 --max-time 60 https:\/\/raw\.githubusercontent\.com\/totblabs\/Multitap\/v9\.9\.9\/compose\.yaml/, 'a connection that hangs does not hold the update');
  assert.equal(files(m)[1], 'name: multitap\n# of 9.9.9\n'); assert.equal(existsSync(join(m.opt, 'compose.yaml.new')), false);
  // The copy: small in the end, whole, and without the installers.
  const [copy, ...more] = m.backups();
  assert.deepEqual(more, []); assert.match(copy, /^multitap-data-[0-9.]+-\d{8}-\d{6}-before-update\.tar\.gz$/);
  assert.ok(updated.out.includes('is backed up: ') && updated.out.includes(copy), updated.out);
  const names = gunzipSync(readFileSync(join(m.opt, 'backups', copy))).toString('latin1');
  for (const name of ['./broker.sqlite', './downloads/releases.json']) assert.ok(names.includes(name), name);
  assert.doesNotMatch(names, /\.exe/);
  assert.doesNotMatch(names, /records\.sqlite/, 'the records are not copied while no server answers');
  assert.equal(readFileSync(join(m.volume, 'records.sqlite'), 'utf8'), 'records', 'and they are where they were');
});

test('what fails while the old server still runs leaves it alone; a release that does not know the staging copies its installers itself', { skip }, t => {
  const m = machine(t), before = files(m);
  const unchanged = (result, said) => {
    assert.equal(result.status, 1, result.out); assert.match(result.out, said);
    assert.deepEqual(files(m), before); assert.equal(m.read('state').trim(), 'running'); assert.equal(m.read('container-version').trim(), VERSION); assert.deepEqual(m.backups(), []);
    assert.doesNotMatch(result.calls, /^(start |compose (up|stop|start|restart))/m);
  };
  unchanged(m.run(['update', '9.9.9'], { FAKE_STAGE: 'ENOSPC: no space left on device, write' }), /Could not put the setup files of 9\.9\.9 into the data volume \(ENOSPC: no space left on device, write\)\. The current server is unchanged\./);
  const noRoom = /The data cannot be backed up\. The current server is unchanged\. Check the disk space: multitap status/;
  unchanged(m.run(['update', '9.9.9'], { FAKE_NO_COPY: '1' }), noRoom);
  // The disk is looked at before the server stops: there must be room for the copy twice (as it is, and small) and 10 MB.
  unchanged(m.run(['update', '9.9.9'], { FAKE_DF_FREE_KB: '9000' }), noRoom);
  unchanged(m.run(['update', '9.9.9'], { MULTITAP_COPY_LIMIT: '20m' }), /MULTITAP_COPY_LIMIT is a number of seconds: 20m/);
  const older = m.run(['update', '9.9.9'], { FAKE_STAGE: 'unknown' });
  assert.equal(older.status, 0, older.out); assert.match(older.out, /Updated to 9\.9\.9\./);
});

test('what fails after that brings the release before back', { skip }, t => {
  const m = machine(t), before = files(m);
  const noCopy = /The data could not be backed up, so nothing was updated\. [0-9.]+ is running again and your data is unchanged\./;
  // A copy that never ends is given up: no server may stay stopped for it.
  for (const [extra, said] of [[{ FAKE_NO_CREATE: '1' }, /Could not make the container of 9\.9\.9 \(Error response from daemon: no space left on device\)\. [0-9.]+ is running and your data is unchanged\./], [{ FAKE_NO_STOP: '1' }, /The server could not be stopped, so nothing was updated\./], [{ FAKE_COPY_FAILS: '1' }, noCopy], [{ FAKE_COPY_STANDS: '1', MULTITAP_COPY_LIMIT: '2' }, noCopy]]) {
    const failed = m.run(['update', '9.9.9'], extra);
    assert.equal(failed.status, 1, failed.out); assert.match(failed.out, said);
    assert.deepEqual(files(m), before); assert.equal(failed.state, 'running'); assert.equal(m.read('container-version').trim(), VERSION); assert.deepEqual(m.backups(), []);
  }
});

test('the ways round: a container that will not start by its name, services of one\'s own, a copy there is no room to make small', { skip }, t => {
  const m = machine(t);
  const composed = m.run(['update', '9.9.9'], { FAKE_NO_START: '1' });
  assert.equal(composed.status, 0, composed.out); assert.equal(composed.state, 'running');
  assert.ok(position(composed.calls, /^start multitap-broker-1$/) < position(composed.calls, /^compose up -d --quiet-pull$/));
  // Another update that was cut off left something behind hours ago; one that runs now has its file there too.
  const cut = 'multitap-data-1.0.0-20250101-010101-before-update.tar.gz.part', now = 'multitap-data-1.0.0-20250102-010101-before-update.tar.ready';
  for (const name of [cut, now]) writeFileSync(join(m.opt, 'backups', name), 'x');
  utimesSync(join(m.opt, 'backups', cut), new Date(Date.now() - 7200000), new Date(Date.now() - 7200000));
  assert.equal(m.run(['update', '9.9.7']).status, 0);
  assert.equal(m.backups().includes(cut), false); assert.equal(m.backups().includes(now), true);
  const full = m.run(['update', '9.9.8'], { FAKE_NO_GZIP: '1', FAKE_OTHER_SERVICE: 'tunnel' });
  assert.equal(full.status, 0, full.out);
  const plain = m.backups().filter(name => name.endsWith('-before-update.tar'));
  assert.equal(plain.length, 1, 'kept as it is: ' + m.backups()); assert.match(full.out, /could not be compressed and stays as it is: .*-before-update\.tar\n.*To go back to it: sudo multitap restore \S*-before-update\.tar\n/);
  assert.ok(m.backups().every(name => !name.endsWith('.part')));
  const after = lines(full.calls), started = after.lastIndexOf('start multitap-broker-1');
  assert.ok(after.slice(started).includes('compose up -d --quiet-pull'), 'the other services follow the new files');
});

test('a closed terminal, a Ctrl+C or the machine shutting down while the server is stopped does not leave it stopped', { skip }, t => {
  const m = machine(t);
  for (const [index, extra] of [{ FAKE_SIGNAL: 'HUP' }, { FAKE_SIGNAL: 'INT' }, { FAKE_SIGNAL: 'TERM' }, { FAKE_STDOUT: '/dev/full' }].entries()) {
    const version = '9.9.' + index, updated = m.run(['update', version], extra);
    assert.equal(updated.status, 0, JSON.stringify(extra) + ' ' + updated.out); assert.equal(updated.state, 'running'); assert.equal(m.read('container-version').trim(), version);
    assert.equal(lines(m.read('copied')).length, index + 1);
  }
});

test('a new version that does not stay is not kept, and what it said last is', { skip }, t => {
  const m = machine(t), before = files(m), log = () => readFileSync(join(m.opt, 'update-failed.log'), 'utf8');
  // It answers, and has started once more by the time it is looked at again.
  const ended = m.run(['update', '9.9.9'], { FAKE_ENDS_AGAIN: '9.9.9', ...noUmask });
  assert.equal(ended.status, 1, ended.out); assert.match(ended.out, /9\.9\.9 started and then ended again\. Went back to [0-9.]+ and the server is running again\. The log of 9\.9\.9: .*update-failed\.log/);
  assert.deepEqual(files(m), before); assert.equal(ended.state, 'running'); assert.equal(m.read('container-version').trim(), VERSION); assert.equal(log(), 'log of 9.9.9\n');
  assert.deepEqual(modes(m.opt, 'update-failed.log') ?? ['600'], ['600'], "root's only");
  // Docker cannot start it at all (its port is taken): nobody waits three minutes for that.
  const from = lines(ended.calls).length, taken = m.run(['update', '9.9.8'], { FAKE_PORT_TAKEN: '9.9.8' });
  assert.equal(taken.status, 1, taken.out); assert.match(taken.out, /9\.9\.8 did not start\. Went back to [0-9.]+ and the server is running again\./);
  assert.deepEqual(files(m), before); assert.equal(taken.state, 'running'); assert.equal(log(), 'Error response from daemon: address already in use\n');
  const calls = lines(taken.calls).slice(from), tried = calls.indexOf('start multitap-broker-1'), back = calls.indexOf('compose up -d');
  assert.ok(tried >= 0 && back > tried && back - tried < 8, calls.slice(tried, back + 1).join('\n'));
});

test('what runs is what counts: settings that name a release which never ran do not pass for an update', { skip }, t => {
  const m = machine(t), cut = () => writeFileSync(join(m.opt, '.env'), ['MULTITAP_VERSION=9.9.9', 'MULTITAP_LANG=en', ...env, ''].join('\n'));
  cut(); // the power went between the settings and the new container
  const failed = m.run(['update', '9.9.9'], { FAKE_BROKEN_RELEASE: '9.9.9' });
  assert.equal(failed.status, 1, failed.out); assert.equal(m.dotenv().MULTITAP_VERSION, VERSION); assert.equal(m.read('container-version').trim(), VERSION); assert.equal(failed.state, 'running');
  cut();
  const updated = m.run(['update', '9.9.9']);
  assert.equal(updated.status, 0, updated.out); assert.match(updated.out, /Updated to 9\.9\.9\./); assert.equal(m.read('container-version').trim(), '9.9.9');
  assert.ok(m.backups().every(name => name.startsWith('multitap-data-' + VERSION + '-')), 'the copy is named after the release its data is of: ' + m.backups());
});

const flock = process.platform !== 'win32' && bash && spawnSync(bash, ['-c', 'command -v flock']).status === 0;
test('a second update waits for the one under way, and so do a backup, a restore and a change of the addresses', { skip: skip || !flock && 'no flock' }, async t => {
  const m = machine(t);
  const beside = async args => {
    const holder = spawn('flock', [join(m.opt, '.update.lock'), 'sh', '-c', 'echo held; sleep 1'], { stdio: ['ignore', 'pipe', 'inherit'] });
    await new Promise(resolve => holder.stdout.once('data', resolve));
    return m.run(args);
  };
  const second = await beside(['update', '9.9.9']);
  assert.equal(second.status, 0, second.out); assert.match(second.out, /Waiting for another update, backup, restore or address change to end\.\n[^]*Updated to 9\.9\.9\./);
  // The next one finds nothing in its way.
  assert.doesNotMatch(m.run(['update', '9.9.8']).out, /Waiting for another/);
  const copied = await beside(['backup']);
  assert.equal(copied.status, 0, copied.out); assert.match(copied.out, /to end\.\n[^]*Data backed up: /);
  const copy = m.backups().find(name => !name.includes('-before-')); assert.ok(copy, String(m.backups()));
  // Before the file is looked into, so that the release it is checked with is the one that restores it.
  assert.match((await beside(['restore', join(m.opt, 'backups', copy), '--yes'])).out, /to end\.\n[^]*Checking the backup file\./);
  const moved = await beside(['address', 'http://192.0.2.21:18480']);
  assert.equal(moved.status, 0, moved.out); assert.match(moved.out, /to end\.\n[^]*Addresses changed\./);
});
