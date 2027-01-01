// What a released server does with a database of this one (docs/design-multi-proxmox.md chapter 9, B4, B5 and B8), with its own code out of
// the repository: 1.2.136, the last one that knows a single Proxmox. A copy of the repository without its history cannot show it.
import test from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { Store } from '../src/store.mjs';
import { snapshotDatabase, sanitizeSnapshot } from '../src/backup-database.mjs';
import { addFurtherProxmox, seedServer, temporaryDirectory, travellingRows } from './backup-fixture.mjs';

const released = '135da279526f4b1ae06358839a477efc3bc25c5c', repository = fileURLToPath(new URL('../../', import.meta.url));
// This project's own git first: on the machine it is developed on there is none beside it.
const own = [join(repository, '.tools/git/cmd/git.exe'), join(repository, '../../.tools/git/cmd/git.exe')].find(path => existsSync(path)) ?? 'git';
const git = (...args) => execFileSync(own, ['-C', repository, ...args], { encoding: 'utf8', maxBuffer: 64 * 1024 * 1024, stdio: ['ignore', 'pipe', 'ignore'], windowsHide: true });
let why = null;
try { assert.equal(JSON.parse(git('show', released + ':server/package.json')).version, '1.2.136'); } catch { why = 'the history of this repository is not here'; }

// The modules of the released server that open a database, each where the others look for it.
async function release(t) {
  const folder = temporaryDirectory(t, 'multitap-released-'), taken = new Set();
  const take = path => {
    if (taken.has(path)) return; taken.add(path);
    const text = git('show', `${released}:server/${path}`); mkdirSync(dirname(join(folder, path)), { recursive: true }); writeFileSync(join(folder, path), text);
    for (const [, name] of text.matchAll(/(?:from|import|new URL)\s*\(?'(\.[^']+\.(?:mjs|json|sql))'/g)) take(new URL(name, 'file:///' + path).pathname.slice(1));
    // The packages are this server's: a file that hands on each, and no link that somebody could clear away through.
    for (const [, name] of text.matchAll(/ from '([a-z][a-z0-9-]*)';/g)) if (!taken.has(name)) {
      taken.add(name); const own = join(folder, 'node_modules', name); mkdirSync(own, { recursive: true });
      writeFileSync(join(own, 'package.json'), JSON.stringify({ name, type: 'module', exports: './index.mjs' })); writeFileSync(join(own, 'index.mjs'), `export * from '${import.meta.resolve(name)}';\nexport { default } from '${import.meta.resolve(name)}';\n`);
    }
  };
  for (const path of ['package.json', 'src/store.mjs', 'src/backup-database.mjs']) take(path);
  const load = name => import(pathToFileURL(join(folder, 'src', name)).href);
  return { Store: (await load('store.mjs')).Store, rebuild: (await load('backup-database.mjs')).rebuildFromBackup };
}
const sha = path => createHash('sha256').update(readFileSync(path)).digest('hex');

test('1.2.136 opens the database of a server with one Proxmox, and not one with a second', { skip: why ?? false }, async t => {
  const old = await release(t), root = temporaryDirectory(t), folder = name => { const path = join(root, name); mkdirSync(path); return path; };
  assert.notEqual(old.Store, Store, 'it is the released code');
  // As an update leaves it: opened by this server, never given a second Proxmox.
  const one = seedServer(folder('one')); one.store.close(); new Store(one.path).close();
  const opened = new old.Store(one.path); assert.equal(opened.registeredVmTargets().length, 3); opened.audit('anything', 'test', ''); opened.close();
  const again = new Store(one.path); assert.equal(again.registeredVmTargets(1).length, 3, 'and this one opens it again'); again.close();

  const two = seedServer(folder('two')); addFurtherProxmox(two); two.store.close();
  const before = sha(two.path); assert.throws(() => new old.Store(two.path), /^Error: database_version_too_new$/); assert.equal(sha(two.path), before, 'nothing of it was changed');
  const back = new Store(two.path); assert.equal(back.registeredVmTargets(2).length, 1); back.close();
});
test('1.2.136 restores a backup of a server with one Proxmox, and refuses one with a second', { skip: why ?? false }, async t => {
  const old = await release(t), root = temporaryDirectory(t);
  const exported = async (name, several) => {
    const folder = join(root, name); mkdirSync(folder); const server = seedServer(folder); if (several) addFurtherProxmox(server);
    const path = join(folder, 'snapshot.sqlite'); await snapshotDatabase(server.store.db, path); sanitizeSnapshot(path); const vaultKey = Buffer.from(server.vault.key); server.store.close();
    return { source: path, work: join(folder, 'work.sqlite'), output: join(folder, 'out.sqlite'), vaultKey };
  };
  const one = await exported('one', false), { proxmox, currentSchemaVersion } = old.rebuild(one); assert.deepEqual([proxmox.readable, currentSchemaVersion], [true, 19]);
  // The column with the number of the connection is not one of its own; everything else came.
  const strip = rows => ({ ...rows, desktops: rows.desktops.map(({ pve_conn: _n, former_id: _id, ...row }) => row) }); assert.deepEqual(strip(travellingRows(one.output)), strip(travellingRows(one.source)));
  const two = await exported('two', true); assert.throws(() => old.rebuild(two), error => error.code === 'backup_schema_newer');
});
