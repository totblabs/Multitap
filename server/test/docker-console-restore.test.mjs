// console-restore-v1 on the machine's side: a restore the admin console asked
// for, done by the helper of the `multitap` command (deploy/docker/multitap,
// "the admin console's server update and restore") on the machine of
// docker-command-fixture.mjs. The request and the two staged files are what
// the server leaves (docker-restore.mjs, its own tests: docker-restore.test.mjs);
// the last test here has the server's real classes make them.
// What this cannot show is real Docker, systemd and a real power cut: that the
// path unit starts the helper again, what has reached the disk, and the limits
// of the containers (tools/oss/console-restore-test.sh is for that).
// Needs bash (Git Bash on Windows); skipped without it.
import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { randomUUID, createHash } from 'node:crypto';
import { mkdirSync, writeFileSync, readFileSync, readdirSync, existsSync, statSync, copyFileSync, cpSync, rmSync, mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, relative } from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import { VERSION } from '../src/restore-cli.mjs';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { BackupService } from '../src/backup.mjs';
import { AccessRuntime } from '../src/access-runtime.mjs';
import { writeBackup } from '../src/backup-format.mjs';
import { snapshotDatabase, sanitizeSnapshot } from '../src/backup-database.mjs';
import { DockerConsoleRestore } from '../src/docker-restore.mjs';
import { seedServer } from './backup-fixture.mjs';
import { bash, posix, commandMachine, noUmask, modes } from './docker-command-fixture.mjs';

const skip = !bash && 'no bash';
// A server at rest, as http.mjs reports it to whoever holds the fence.
const quiet = () => ({ protocol: 'server-access-activity-v1', fence: true, connections: { people: 0, sessions: 0, consoles: 0 },
  activity: { protocol: 'activity-v1', sessions: { total: 0, stream: 0, attached: 0, tickets: 0 },
    channels: { clipboard: 0, clipboardTransfers: 0, drive: 0, driveShares: 0, driveRequests: 0, usb: 0, usbDevices: 0, print: 0, printTransfers: 0 },
    operations: { display: 0, sessionCleanup: 0, hostUpdates: 0, power: 0 }, hosts: { connected: 0 }, live: { channels: 0 }, sinceActivityMs: 1000, uptimeMs: 5000 } });
const sha = bytes => createHash('sha256').update(bytes).digest('hex');
function files(directory) {
  const out = {};
  const walk = path => { for (const name of readdirSync(path)) { const full = join(path, name); if (statSync(full).isDirectory()) walk(full); else out[relative(directory, full).replaceAll('\\', '/')] = sha(readFileSync(full)); } };
  walk(directory);
  return out;
}
// The data the server lives on. backup-work is its working folder, emptied at every start.
const dataOf = directory => Object.fromEntries(Object.entries(files(directory)).filter(([name]) => !name.startsWith('backup-work/')));
const shell = (text, ...args) => { const result = spawnSync(bash, ['-c', text, 'sh', ...args], { encoding: 'utf8' }); assert.equal(result.status, 0, result.stderr); return result.stdout; };

// Server B is the one that runs here; A's database and vault key are what its administrator restores.
let made;
before(() => {
  if (skip) return;
  made = mkdtempSync(join(tmpdir(), 'multitap-console-restore-made-'));
  for (const seed of ['a', 'b']) { mkdirSync(join(made, seed)); seedServer(join(made, seed), { seed }).store.close(); }
});
after(() => { if (made) rmSync(made, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 }); });

// The backup file of server A, as its console makes it.
const passphrase = 'a restore from the console 42!';
async function backupOfA(m) {
  const a = join(m.root, 'a'), snapshot = join(m.root, 'snapshot.sqlite'), path = join(m.root, 'a.mtbk'); mkdirSync(a);
  const seeded = seedServer(a, { seed: 'a' });
  await snapshotDatabase(seeded.store.db, snapshot); sanitizeSnapshot(snapshot); const key = Buffer.from(seeded.vault.key); seeded.store.close();
  await writeBackup({ passphrase, createdAt: '2026-11-10T07:30:00.000Z', serverVersion: VERSION, kdf: { name: 'scrypt', N: 32768, r: 8, p: 1 }, databasePath: snapshot, outputPath: path,
    manifest: { schema: 1, origin: 'https://vdi-a.fixture.example', deploymentKind: 'docker', database: { schemaVersion: 19 }, vaultKey: key.toString('base64'), serverAccess: null, excluded: [] } });
  return { path, key };
}

function machine(t) {
  const base = commandMachine(t, { version: VERSION, prefix: 'multitap-console-restore-', env: ['MULTITAP_SERVER_ADDRESS=192.0.2.20', 'MULTITAP_HTTP_ORIGIN=http://192.0.2.20:18480', 'MULTITAP_ALLOW_INSECURE_HTTP=1', 'MULTITAP_PUBLISH_PORT=0.0.0.0:18480'] });
  // The kernel's limits belong to the machine these tests run on: there are none to read here (docker-multitap-command.test.mjs has those).
  const m = { ...base, run: (args, extra = {}) => base.run(args, { MULTITAP_KERNEL_DIR: posix(join(base.root, 'kernel')), ...extra }) };
  const shared = join(m.opt, 'console'), a = join(made, 'a');
  for (const name of ['request', 'state']) mkdirSync(join(shared, name), { recursive: true });
  cpSync(join(made, 'b'), m.volume, { recursive: true });
  for (const name of ['downloads', 'access']) mkdirSync(join(m.volume, name));
  writeFileSync(join(m.volume, 'downloads', 'MultitapClient.exe'), 'client of B'); writeFileSync(join(m.volume, 'downloads', 'releases.json'), '[]');
  writeFileSync(join(m.volume, 'access', 'policy.json'), 'the addresses of B');
  // records-file-v1: the records of the apps and Hosts, in a file of their own that no restore copies or replaces.
  writeFileSync(join(m.volume, 'records.sqlite'), 'records of B'); writeFileSync(join(m.volume, 'records.sqlite-wal'), 'their log');
  const db = new DatabaseSync(join(a, 'broker.sqlite'), { readOnly: true }), schemaVersion = db.prepare('PRAGMA user_version').get().user_version; db.close();
  const database = readFileSync(join(a, 'broker.sqlite')), vault = readFileSync(join(a, 'vault.key'));
  // What the server leaves: the two files in its staging folder on the volume, and the request.
  const requestOf = (operationId, change = {}) => ({ schema: 1, operationId, fromVersion: VERSION, database: { sha256: sha(database), size: database.length }, vault: { sha256: sha(vault) }, schemaVersion, ...change });
  const request = join(shared, 'request', 'restore.json');
  const stage = change => {
    const operationId = randomUUID(), staging = join(m.volume, 'backup-work', 'restore', operationId);
    mkdirSync(staging, { recursive: true });
    for (const name of ['broker.sqlite', 'vault.key']) copyFileSync(join(a, name), join(staging, name));
    writeFileSync(request, JSON.stringify(requestOf(operationId, change)) + '\n');
    return operationId;
  };
  const state = () => { const path = join(shared, 'state', 'restore.json'); return existsSync(path) ? JSON.parse(readFileSync(path, 'utf8')) : null; };
  const ended = () => { const { state: how, errorCode } = state(); return [how, errorCode]; };
  const marker = join(shared, 'restoring'), half = join(shared, 'half-restored');
  const log = () => readFileSync(join(shared, 'last-restore.log'), 'utf8');
  const server = text => writeFileSync(join(m.fake, 'state'), text + '\n');
  // A copy of server A, as `multitap backup` made it there.
  const copyOfA = () => { const file = join(m.root, 'multitap-data-1.0.0-20261201-090000.tar.gz'); shell('tar czf "$1" -C "$2" .', posix(file), posix(a)); return file; };
  // The state after a restore that was cut off once the copy was whole: the server is stopped and the volume half A's.
  const cutOff = (operationId = randomUUID()) => {
    const copy = `multitap-data-${VERSION}-20261227-101500-before-restore.tar`;
    const whole = dataOf(m.volume);
    shell('tar --format=posix -cf "$1" --anchored "--exclude=./downloads/*.exe" "--exclude=./records.sqlite*" -C "$2" .', posix(join(m.opt, 'backups', copy)), posix(m.volume));
    copyFileSync(join(a, 'broker.sqlite'), join(m.volume, 'broker.sqlite')); writeFileSync(join(m.volume, 'vault.key'), '');
    writeFileSync(marker, `${operationId} ${copy} 2026-12-27T01:15:00Z\n`); server('stopped');
    return { operationId, copy, whole };
  };
  return { ...m, shared, a, database, vault, request, requestOf, stage, state, ended, marker, half, log, server, copyOfA, cutOff };
}
const runs = m => m.read('state').trim();

test('a restore the console asked for: the data is the backup\'s, the rest of the volume stays, and a small copy of the data before it is kept', { skip }, t => {
  const m = machine(t), operationId = m.stage(), before = files(m.volume);
  const ran = m.run(['console-run']);
  assert.equal(ran.status, 0, ran.out);
  assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, 'succeeded', null], m.log());
  assert.equal(existsSync(m.request), false, 'the request is taken'); assert.equal(existsSync(m.marker), false); assert.equal(runs(m), 'running');
  // Replaced: the database and the vault key. Kept: the addresses and the download files.
  assert.deepEqual(readFileSync(join(m.volume, 'vault.key')), m.vault); assert.deepEqual(readFileSync(join(m.volume, 'broker.sqlite')), m.database);
  for (const name of ['access/policy.json', 'downloads/MultitapClient.exe', 'downloads/releases.json', 'records.sqlite', 'records.sqlite-wal']) assert.equal(files(m.volume)[name], before[name], name);
  // First the files are looked at beside the running server, then it stops, then all of its data is copied and on the disk, then they go in.
  const at = text => { const index = ran.calls.search(text); assert.ok(index >= 0, text + '\n' + ran.calls); return index; };
  const order = [/ console-check /, /^compose stop broker$/m, /^sync .*-before-restore\.tar\.part$/m, / console-apply /, /^compose start broker$/m].map(at);
  assert.deepEqual(order, [...order].sort((x, y) => x - y), ran.calls);
  assert.equal(m.read('copied'), 'stopped\n', 'copied at rest, once');
  // The copy: whole and as it was written while it may have to go back, small afterwards.
  assert.match(m.read('backups-at-apply'), /^multitap-data-[0-9.]+-\d{8}-\d{6}-before-restore\.tar\n$/);
  const [copy, ...more] = m.backups();
  assert.match(copy, /^multitap-data-[0-9.]+-\d{8}-\d{6}-before-restore\.tar\.gz$/); assert.deepEqual(more, []);
  const unpacked = join(m.root, 'unpacked'); mkdirSync(unpacked);
  shell('tar xzf "$1" -C "$2"', posix(join(m.opt, 'backups', copy)), posix(unpacked));
  assert.deepEqual(Object.keys(before).filter(name => !(name in files(unpacked))).sort(), ['downloads/MultitapClient.exe', 'records.sqlite', 'records.sqlite-wal'], 'all of the data, without the app\'s setup file and the records');
  for (const [name, hash] of Object.entries(dataOf(unpacked))) assert.equal(hash, before[name], name);
  assert.match(m.log(), /Restored\. Server [0-9.]+ is answering\./);
  // Nothing is left to do.
  const calls = m.read('calls'), idle = m.run(['console-run']);
  assert.equal(idle.status, 0); assert.equal(m.read('calls'), calls);
});

test('a request that is not this server\'s to do changes nothing, says why and is gone', { skip }, t => {
  const m = machine(t), changed = 'f'.repeat(64);
  const cases = [
    ['not a request', () => writeFileSync(m.request, 'rm -rf /'), 'restore_command_invalid'],
    ['an extra field', () => m.stage({ image: 'evil/broker' }), 'restore_command_invalid'],
    ['a path where a hash belongs', () => m.stage({ vault: { sha256: '../../../etc/shadow' } }), 'restore_command_invalid'],
    ['a folder of that name, with something in it', () => { mkdirSync(m.request); writeFileSync(join(m.request, 'more'), 'x'); }, 'restore_command_invalid'],
    ['made by another release', () => m.stage({ fromVersion: '0.0.1' }), 'restore_installation_changed'],
    ['staged files that are not the ones it names', () => m.stage({ vault: { sha256: changed } }), 'restore_staging_changed'],
    ['no staged files', () => { const operationId = m.stage(); rmSync(join(m.volume, 'backup-work', 'restore', operationId), { recursive: true }); }, 'restore_staging_invalid'],
  ];
  for (const [why, ask, code] of cases) {
    ask();
    const before = dataOf(m.volume), calls = m.read('calls').length, result = m.run(['console-run']);
    assert.equal(result.status, 0, why + '\n' + result.out);
    assert.deepEqual(m.ended(), ['failed', code], why); assert.equal(m.state().operationId === '', code === 'restore_command_invalid', why);
    assert.equal(existsSync(m.request), false, why + ': the request is removed'); assert.equal(existsSync(m.marker), false, why);
    assert.deepEqual(dataOf(m.volume), before, why); assert.deepEqual(m.backups(), [], why);
    assert.doesNotMatch(m.read('calls').slice(calls), /^compose (stop|start|up)/m, why + ': the server is left alone'); assert.equal(runs(m), 'running');
  }
  // A stopped server is not restored from a request either, and not started by one.
  m.stage(); m.server('stopped'); m.run(['console-run']);
  assert.deepEqual(m.ended(), ['failed', 'restore_installation_changed']); assert.equal(runs(m), 'stopped');
});

test('a request the server takes back at the moment it is taken is not done', { skip }, t => {
  const m = machine(t), before = files(m.volume); m.stage();
  // The server's own removal comes first, by as little as it can.
  writeFileSync(join(m.root, 'bin', 'mv'), '#!/usr/bin/env bash\ncase "$*" in *request/restore.json*) rm -f "$MULTITAP_DIR/console/request/restore.json" ;; esac\ncommand -p mv "$@"\n', { mode: 0o755 });
  const staged = files(m.volume), ran = m.run(['console-run']);
  assert.equal(ran.status, 0, ran.out); assert.equal(m.state(), null, 'nothing is said about it'); assert.equal(ran.calls, '', 'and nothing done');
  assert.deepEqual(files(m.volume), staged); assert.ok(Object.keys(staged).length > Object.keys(before).length);
  for (const path of [m.request, m.marker, join(m.shared, 'taken')]) assert.equal(existsSync(path), false, path);
});

test('without a whole copy of the data nothing is replaced, and the server runs on', { skip }, t => {
  const m = machine(t), before = dataOf(m.volume);
  const refused = (extra, why) => {
    m.stage(); const calls = m.read('calls').length, result = m.run(['console-run'], extra);
    assert.equal(result.status, 0, result.out);
    assert.deepEqual(m.ended(), ['failed', 'restore_backup_failed'], why); assert.equal(runs(m), 'running', why); assert.equal(existsSync(m.marker), false, why);
    assert.deepEqual(dataOf(m.volume), before, why); assert.deepEqual(m.backups(), [], why);
    const done = m.read('calls').slice(calls); assert.doesNotMatch(done, /console-apply/, why);
    return done;
  };
  assert.doesNotMatch(refused({ FAKE_NO_COPY: '1' }, 'no room for the copy'), /compose stop/, 'found before the server is stopped');
  assert.match(refused({ FAKE_COPY_FAILS: '1' }, 'the copy ends in the middle'), /compose stop broker\n[^]*compose start broker\n/);
  refused({ FAKE_COPY_LACKS: 'vault.key' }, 'a copy that could not go back');
});

test('a copy that takes too long keeps no server waiting: it runs again before the container of that copy has ended', { skip }, t => {
  const m = machine(t), before = dataOf(m.volume); m.stage();
  const result = m.run(['console-run'], { FAKE_COPY_STANDS: 'late', MULTITAP_COPY_LIMIT: '6' });
  assert.equal(result.status, 0, result.out);
  assert.deepEqual(m.ended(), ['failed', 'restore_backup_failed'], m.log()); assert.equal(m.read('copy-ended').trim(), 'running', m.log());
  assert.deepEqual(dataOf(m.volume), before); assert.deepEqual(m.backups(), []); assert.equal(existsSync(m.marker), false);
});

test('a server that cannot be stopped keeps its data and runs on', { skip }, t => {
  const m = machine(t), before = dataOf(m.volume); m.stage();
  const result = m.run(['console-run'], { FAKE_NO_STOP: '1' });
  assert.equal(result.status, 0, result.out);
  assert.deepEqual(m.ended(), ['failed', 'restore_stop_failed'], m.log()); assert.equal(runs(m), 'running');
  assert.deepEqual(dataOf(m.volume), before); assert.deepEqual(m.backups(), []); assert.equal(existsSync(m.marker), false);
  assert.match(m.read('calls'), /compose stop broker\n[^]*compose start broker\n/, 'started again: the stop may have gone half way');
});

test('files that do not go in, and a restored server that does not answer: the data from before goes back and the server runs with it', { skip }, t => {
  for (const [extra, code] of [[{ FAKE_FAIL_APPLY: '1' }, 'restore_staging_changed'], [{ FAKE_BROKEN_RESTORE: '1' }, 'restore_health_failed']]) {
    const m = machine(t), operationId = m.stage(), before = dataOf(m.volume);
    const result = m.run(['console-run'], { ...extra, ...noUmask });
    assert.equal(result.status, 0, result.out);
    assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, 'rolled_back', code], m.log());
    assert.deepEqual(dataOf(m.volume), before, code); assert.equal(runs(m), 'running');
    for (const path of [m.marker, m.half]) assert.equal(existsSync(path), false, path);
    // What went back is on the disk before the server starts with it: an empty database would be a server without accounts.
    assert.match(result.calls, /^run [^\n]* xf - -C \/data [^\n]*\nsync\ncompose start broker\n/m, code);
    assert.equal(m.backups().length, 1); assert.match(m.backups()[0], /-before-restore\.tar\.gz$/);
    assert.match(m.log(), /Went back to the state before the restore\. The server is running again/);
    assert.equal(existsSync(join(m.opt, 'restore-failed.log')), code === 'restore_health_failed', 'the log of the server that did not answer');
    // The copy holds the vault key: root's only.
    const kept = [join('backups', m.backups()[0]), ...code === 'restore_health_failed' ? ['restore-failed.log'] : []];
    assert.deepEqual(modes(m.opt, ...kept) ?? kept.map(() => '600'), kept.map(() => '600'));
  }
});

test('when the data cannot go back either, no command starts a server with half of it, and the copy that stayed brings it back', { skip }, t => {
  const m = machine(t), before = dataOf(m.volume); m.stage();
  const failed = m.run(['console-run'], { FAKE_FAIL_APPLY: '1', FAKE_NO_UNPACK: '1' });
  assert.equal(failed.status, 0, failed.out);
  assert.deepEqual(m.ended(), ['recovery_required', 'restore_recovery_required'], m.log()); assert.equal(runs(m), 'stopped');
  assert.equal(existsSync(m.marker), false, 'not tried again by itself');
  const [copy, ...more] = m.backups();
  assert.match(copy, /-before-restore\.tar$/); assert.deepEqual(more, []);
  const way = `sudo multitap restore ${posix(m.opt)}/backups/${copy}`;
  assert.ok(m.log().includes(way), m.log());
  const shown = m.run(['status']);
  assert.ok(shown.out.includes(way), shown.out); assert.doesNotMatch(shown.out, /To start it: multitap start/);
  // Nor is it kept as a backup, or replaced by another one: that copy comes first.
  for (const args of [['start'], ['restart'], ['backup'], ['update', '9.9.9'], ['address', 'http://192.0.2.20:18480'], ['restore', posix(m.copyOfA()), '--yes']]) {
    const refused = m.run(args);
    assert.equal(refused.status, 1, args[0] + '\n' + refused.out); assert.ok(refused.out.includes(way), args[0] + '\n' + refused.out); assert.equal(runs(m), 'stopped', args[0]);
  }
  assert.deepEqual(m.backups(), [copy]);
  // It fails once more, and is still the way back.
  const again = m.run(['restore', posix(join(m.opt, 'backups', copy))], { FAKE_NO_UNPACK: '1' });
  assert.equal(again.status, 1, again.out); assert.ok(again.out.includes(way), again.out); assert.equal(runs(m), 'stopped'); assert.equal(existsSync(m.half), true);
  const back = m.run(['restore', posix(join(m.opt, 'backups', copy))]);
  assert.equal(back.status, 0, back.out); assert.match(back.out, /Went back to the state before the restore\. The server is running again/);
  assert.deepEqual(dataOf(m.volume), before, 'all of it, the addresses too'); assert.equal(runs(m), 'running');
  assert.deepEqual(m.ended(), ['rolled_back', 'restore_interrupted']); assert.equal(existsSync(m.half), false); assert.deepEqual(m.backups(), [copy + '.gz']);
  const start = m.run(['start']); assert.equal(start.status, 0, start.out);
});

test('on a full disk the mark of half of the data is made all the same, or the way back is tried again', { skip }, t => {
  const full = (m, ...names) => { for (const name of names) writeFileSync(join(m.root, 'bin', name), `#!/usr/bin/env bash\ncase "$*" in *half-restored*) echo 'No space left on device' >&2; exit 1 ;; esac\ncommand -p ${name} "$@"\n`, { mode: 0o755 }); };
  const m = machine(t); m.stage(); full(m, 'cp');
  assert.equal(m.run(['console-run'], { FAKE_FAIL_APPLY: '1', FAKE_NO_UNPACK: '1' }).status, 0);
  assert.deepEqual(m.ended(), ['recovery_required', 'restore_recovery_required'], m.log()); assert.deepEqual([existsSync(m.marker), existsSync(m.half)], [false, true]);
  const start = m.run(['start']); assert.equal(start.status, 1, start.out); assert.equal(runs(m), 'stopped');

  // Not even a second name for it: the first mark stays, no end is said, and the next command puts the data back first.
  const n = machine(t), before = dataOf(n.volume); n.stage(); full(n, 'cp', 'ln');
  const cut = n.run(['console-run'], { FAKE_FAIL_APPLY: '1', FAKE_NO_UNPACK: '1' });
  assert.equal(cut.status, 1, 'systemd starts the helper again\n' + cut.out); assert.deepEqual([existsSync(n.marker), existsSync(n.half)], [true, false]); assert.equal(n.state().state, 'applying'); assert.equal(runs(n), 'stopped');
  const next = n.run(['start']);
  assert.equal(next.status, 0, next.out); assert.deepEqual(dataOf(n.volume), before); assert.equal(runs(n), 'running'); assert.deepEqual(n.ended(), ['rolled_back', 'restore_interrupted']);
});

test('Docker itself starts anew in the middle, as an update of it does: the server runs with its data as before', { skip }, t => {
  // While the copy is made, while the files go in, and on the way back: while the copy is unpacked, and as the server starts.
  for (const [moment, ...end] of [['copy', 'failed', 'restore_backup_failed'], ['apply', 'rolled_back', 'restore_failed'], ['unpack', 'rolled_back', 'restore_staging_changed'], ['start', 'rolled_back', 'restore_staging_changed']]) {
    const m = machine(t), before = dataOf(m.volume); m.stage();
    const ran = m.run(['console-run'], { FAKE_DOCKER_RESTARTS: moment });
    assert.equal(ran.status, 0, ran.out); assert.match(ran.calls, /^info$/m, 'waited for');
    assert.deepEqual(m.ended(), end, moment + '\n' + m.log()); assert.equal(runs(m), 'running', moment); assert.deepEqual(dataOf(m.volume), before, moment);
    for (const path of [m.marker, m.half]) assert.equal(existsSync(path), false, path);
  }
});

test('a restore that is cut off anywhere ends at the next start of the helper: the data from before, and a server that runs', { skip }, t => {
  for (const [moment, end] of [['check', 'failed'], ['copy', 'failed'], ['apply', 'rolled_back'], ['start', 'rolled_back']]) {
    const m = machine(t), operationId = m.stage(), before = dataOf(m.volume);
    const cut = m.run(['console-run'], { FAKE_CUT: moment });
    assert.notEqual(cut.status, 0, moment); assert.equal(existsSync(m.marker), true, moment + ': marked from the start\n' + readdirSync(m.shared)); assert.equal(m.state().state === 'succeeded', false);
    if (['copy', 'apply'].includes(moment)) assert.equal(runs(m), 'stopped', moment);
    const next = m.run(['console-run']);
    assert.equal(next.status, 0, next.out);
    assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, end, 'restore_interrupted'], moment + '\n' + m.log());
    assert.deepEqual(dataOf(m.volume), before, moment); assert.equal(runs(m), 'running', moment); assert.equal(existsSync(m.marker), false, moment);
    assert.deepEqual(m.backups().filter(name => !name.endsWith('-before-restore.tar.gz')), [], moment + ': no part of a copy is left');
  }
});

test('a power cut in the middle, as the disk has it afterwards', { skip }, t => {
  const m = machine(t);
  // The copy is whole, the data half replaced, and Docker still runs the container that was putting files in: that one
  // ends before anything is put back beside it.
  let { operationId, whole } = m.cutOff(); writeFileSync(join(m.fake, 'writer'), '');
  assert.equal(m.run(['console-run']).status, 0);
  assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, 'rolled_back', 'restore_interrupted'], m.log());
  assert.deepEqual(dataOf(m.volume), whole); assert.equal(runs(m), 'running'); assert.equal(m.read('beside'), '', 'nothing beside the container that was left');
  assert.equal(m.state().startedAt, '2026-12-27T01:15:00Z');

  // The copy was still being made: the data was not touched yet, and what there is of the copy cannot become a whole one.
  const kept = m.backups(); ({ operationId } = m.cutOff());
  const part = m.backups().find(name => name.endsWith('.tar')), data = dataOf(m.volume);
  writeFileSync(join(m.opt, 'backups', part + '.part'), readFileSync(join(m.opt, 'backups', part)).subarray(0, 4096)); rmSync(join(m.opt, 'backups', part));
  assert.equal(m.run(['console-run']).status, 0);
  assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, 'failed', 'restore_interrupted'], m.log());
  assert.deepEqual(dataOf(m.volume), data); assert.equal(runs(m), 'running'); assert.deepEqual(m.backups(), kept);

  // The end had been said already, and the power went before the mark did: nothing goes back over a restore that is done.
  ({ operationId } = m.cutOff()); m.server('running');
  const done = { schema: 1, operationId, state: 'succeeded', errorCode: null, startedAt: '2026-12-27T01:15:00Z', updatedAt: '2026-12-27T01:16:00Z' }, restored = files(m.volume);
  writeFileSync(join(m.shared, 'state', 'restore.json'), JSON.stringify(done) + '\n');
  let calls = m.read('calls');
  const untouched = () => assert.doesNotMatch(m.read('calls').slice(calls.length), /^(compose|run|rm) /m, 'nothing was stopped, copied or put back');
  assert.equal(m.run(['console-run']).status, 0);
  assert.deepEqual(m.state(), done); assert.deepEqual(files(m.volume), restored); assert.equal(existsSync(m.marker), false); untouched();

  // A mark with nothing in it: the power went before it was on the disk, and nothing had been stopped before it was.
  writeFileSync(m.marker, ''); calls = m.read('calls');
  assert.equal(m.run(['console-run']).status, 0); assert.equal(existsSync(m.marker), false); untouched();
});

test('a way back that cannot be tried yet is tried again, and a copy that is damaged is not put back', { skip }, async t => {
  const m = machine(t), { copy, whole } = m.cutOff(), half = dataOf(m.volume);
  // Docker does not answer yet, as it may at a start of the machine: a status that has systemd start the helper again.
  const early = m.run(['console-run'], { FAKE_DOCKER_DOWN: '1' });
  assert.equal(early.status, 1, early.out); assert.equal(existsSync(m.marker), true); assert.equal(m.state(), null); assert.deepEqual(dataOf(m.volume), half);
  // Somebody who starts the server by hand meets the same: the data from before goes back first.
  const start = m.run(['start']);
  assert.equal(start.status, 0, start.out); assert.match(start.out, /A restore from the admin console has not ended yet\. That comes first\./);
  assert.deepEqual(dataOf(m.volume), whole); assert.deepEqual(m.ended(), ['rolled_back', 'restore_interrupted']); assert.equal(runs(m), 'running'); assert.equal(existsSync(m.marker), false);

  const n = machine(t), cut = n.cutOff(), path = join(n.opt, 'backups', cut.copy), left = dataOf(n.volume);
  assert.equal(cut.copy, copy); writeFileSync(path, readFileSync(path).subarray(0, 20000));
  assert.equal(n.run(['console-run']).status, 0);
  assert.deepEqual(n.ended(), ['recovery_required', 'restore_recovery_required'], n.log());
  assert.deepEqual(dataOf(n.volume), left, 'the volume is not emptied for a copy that cannot go in'); assert.equal(runs(n), 'stopped'); assert.equal(n.run(['start']).status, 1);
  // That copy itself is refused as damaged. Any other backup ends it.
  const damaged = n.run(['restore', posix(path), '--yes']);
  assert.equal(damaged.status, 1); assert.match(damaged.out, /The backup copy is damaged/); assert.equal(runs(n), 'stopped');
  // One that fails too leaves the server stopped as well: what goes back is half of its data.
  const { path: file } = await backupOfA(n), stays = /The server stays stopped: its data is not whole\./;
  for (const [extra, why] of [[{ FAKE_FAIL_APPLY: '1' }, /Reason: The checked restore files changed afterwards\. {2}Try again, or restore another backup/], [{ FAKE_NO_SAVE: '1' }, /Could not make the safety backup, so nothing was restored\./]]) {
    const failed = n.run(['restore', posix(file), '--yes'], { MULTITAP_BACKUP_PASSPHRASE: passphrase, ...extra });
    assert.equal(failed.status, 1, failed.out); assert.match(failed.out, why); assert.match(failed.out, stays); assert.doesNotMatch(failed.out, /running again|started again/);
    assert.equal(runs(n), 'stopped'); assert.equal(existsSync(n.half), true); assert.deepEqual(dataOf(n.volume), left);
  }
  assert.equal(n.run(['start']).status, 1);
  const other = n.run(['restore', posix(n.copyOfA()), '--yes']);
  assert.equal(other.status, 0, other.out); assert.deepEqual(readFileSync(join(n.volume, 'vault.key')), n.vault); assert.equal(runs(n), 'running');
  assert.equal(existsSync(n.half), false); assert.equal(n.run(['start']).status, 0);
});

test('the server\'s own side and the helper together: a file uploaded in the console, the restore, and the restored server\'s record of it', { skip }, async t => {
  // Hooks run in the order they were registered: what this test opens is closed before the machine's folder goes.
  const opened = []; t.after(() => { for (const side of opened) side.close(); });
  const m = machine(t), origin = 'http://192.0.2.20:18480', owner = 'administrator-session', { path } = await backupOfA(m);
  // The helper says what it does; server B's own classes on its volume and that folder.
  assert.equal(m.run(['console-helper']).status, 0);
  const open = () => {
    const store = new Store(join(m.volume, 'broker.sqlite')), accessRuntime = new AccessRuntime({ client: {} });
    const restoreClient = new DockerConsoleRestore({ consoleDir: m.shared, currentVersion: VERSION, pollMs: 5 });
    restoreClient.attach({ activity: quiet, endConnections: () => ({ protocol: 'server-access-connections-v1', fence: true }) });
    const service = new BackupService({ store, vault: Vault.open(join(m.volume, 'vault.key')), directory: join(m.volume, 'backup-work'), version: VERSION, origin, deploymentKind: 'docker', restoreClient, accessRuntime, afterRestoreDelayMs: 60000 });
    const side = { store, service, restoreClient, close() { if (!store.closed) { service.close(); accessRuntime.close(); store.close(); store.closed = true; } } };
    opened.push(side); return side;
  };
  const running = open(), bytes = readFileSync(path), { uploadId, chunkBytes } = await running.service.beginUpload({ size: bytes.length, owner, actor: 'ownerb' });
  for (let offset = 0; offset < bytes.length; offset += chunkBytes) await running.service.appendUpload({ uploadId, owner, offset, data: bytes.subarray(offset, offset + chunkBytes).toString('base64') });
  await running.service.inspect({ uploadId, owner, passphrase, actor: 'ownerb' });
  const { operationId } = await running.service.apply({ uploadId, owner, actor: 'ownerb', actorName: 'ownerb' });
  await running.restoreClient.task;
  assert.deepEqual([running.restoreClient.view().state, existsSync(m.request)], ['applying', true], JSON.stringify(running.restoreClient.view()));
  running.close(); // the helper stops the server

  const ran = m.run(['console-run']);
  assert.equal(ran.status, 0, ran.out); assert.deepEqual([m.state().operationId, ...m.ended()], [operationId, 'succeeded', null], m.log());
  const restored = open(), record = restored.service.startup();
  assert.ok(restored.store.findUser('ownera')); assert.equal(restored.store.findUser('ownerb') ?? null, null);
  assert.deepEqual([record.operationId, record.actor, record.backup.origin], [operationId, 'ownerb', 'https://vdi-a.fixture.example']);
  const told = await restored.service.status({ owner });
  assert.deepEqual([told.restore.supported, told.restore.state, told.restore.operationId, told.restore.busy], [true, 'succeeded', operationId, false]);
});
