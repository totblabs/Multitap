// update-space-v1 (src/update-space.mjs): what the next update of a Docker server needs of its disk and what the setup
// files take of it. The line 홈 makes of it is in admin-ui-update-space.test.mjs, `multitap status` and `multitap backup`
// in docker-multitap-command.test.mjs.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { mkdtempSync, mkdirSync, writeFileSync, truncateSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ServerResources, dataSize } from '../src/admin-resources.mjs';
import { updateSpace } from '../src/update-space.mjs';
import { buildServer } from '../src/http.mjs';
import { Store } from '../src/store.mjs';
import { Vault } from '../src/vault.mjs';
import { newToken, tokenHash } from '../src/security.mjs';

const MB = 1024 * 1024, rest = 400 * MB;
const row = (version, size, product = 'client') => ({ product, version, filename: `Multitap${product === 'host' ? '-Host' : ''}-${version}-windows-x64.exe`, size, sha256: 'a'.repeat(64) });
const apk = (version, size, abi) => ({ product: 'android-client', version, abi, format: 'apk', filename: `Multitap-${version}-android-${abi}.apk`, size, sha256: 'b'.repeat(64) });
// What this server offers: the newest of each product, 3 + 5 + 3 MB. It keeps one older version.
const offered = [row('1.0.10', 3 * MB), row('1.0.9', 5 * MB, 'host'), apk('1.0.8', 1 * MB, 'arm64-v8a'), apk('1.0.8', 1 * MB, 'armeabi-v7a'), apk('1.0.8', 1 * MB, 'x86_64')], listed = [row('1.0.9', 2 * MB), ...offered];
function data(t, entries = listed) {
  const root = mkdtempSync(join(tmpdir(), 'multitap-update-space-')), downloads = join(root, 'downloads');
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const file = (path, size) => { writeFileSync(path, ''); truncateSync(path, size); };
  mkdirSync(downloads); for (const entry of entries) file(join(downloads, entry.filename), entry.size);
  // Also setup files: one that the list does not name (another release's on its way in or out).
  file(join(downloads, 'Multitap-1.0.7-windows-x64.exe'), 4 * MB);
  writeFileSync(join(downloads, 'releases.json'), JSON.stringify(entries)); file(join(downloads, 'note.txt'), 1 * MB); file(join(root, 'broker.sqlite'), 6 * MB);
  return { root, downloads };
}
const kept = 2 + 3 + 5 + 3 + 4; // MB of setup files

test('an update needs its image, the setup files once more and two copies of the rest of the data', async t => {
  const { root, downloads } = data(t), whole = await dataSize(root), list = Buffer.byteLength(JSON.stringify(listed));
  assert.equal(whole, (kept + 7) * MB + list);
  assert.deepEqual(await updateSpace(downloads, whole), { neededBytes: rest + 3 * 11 * MB + 2 * (7 * MB + list), installerBytes: kept * MB });
  // Nothing is said from a number that is not known: the size of the data, or what a release brings.
  assert.equal(await updateSpace(downloads, null), null);
  for (const text of ['[]', '{', '']) { writeFileSync(join(downloads, 'releases.json'), text); assert.equal(await updateSpace(downloads, whole), null); }
  assert.equal(await updateSpace(join(root, 'none'), whole), null);
});

test('the records are no part of the copy an update makes, so they need no room twice', async t => {
  const { root, downloads } = data(t), list = Buffer.byteLength(JSON.stringify(listed));
  const file = (name, size) => { writeFileSync(join(root, name), ''); truncateSync(join(root, name), size); };
  file('records.sqlite', 30 * MB); file('records.sqlite-wal', 4 * MB); file('records.sqlite-shm', 32768); file('records.sqlite.damaged-1767000000000', 2 * MB);
  const whole = await dataSize(root);
  assert.equal(whole, (kept + 7 + 36) * MB + 32768 + list, 'the size of the data says what is on the disk');
  assert.deepEqual(await updateSpace(downloads, whole, root), { neededBytes: rest + 3 * 11 * MB + 2 * (7 * MB + list), installerBytes: kept * MB });
  const server = new ServerResources({ dataDir: root, downloadDir: downloads, deploymentKind: 'docker', statfs: async () => ({ bavail: 1, bsize: 1, blocks: 1, bfree: 1 }) });
  assert.equal((await server.updateSpace())?.neededBytes, rest + 3 * 11 * MB + 2 * (7 * MB + list));
});

test('the command reads the same two numbers from a container of the image, in KB', t => {
  const { root } = data(t), cli = fileURLToPath(new URL('../src/update-space-cli.mjs', import.meta.url)), run = folder => spawnSync(process.execPath, [cli, folder], { encoding: 'utf8' });
  const said = run(root), list = Buffer.byteLength(JSON.stringify(listed));
  assert.equal(said.status, 0, said.stderr);
  assert.equal(said.stdout, `needed=${Math.ceil((rest + 3 * 11 * MB + 2 * (7 * MB + list)) / 1024)}\ninstallers=${kept * 1024}\n`);
  const nothing = run(join(root, 'none'));
  assert.equal(nothing.status, 1); assert.equal(nothing.stdout + nothing.stderr, '');
});

test('only a Docker server is asked, and both sizes are of one moment', async t => {
  const { root, downloads } = data(t), statfs = async () => ({ bsize: 4096, blocks: 1000 * 256, bavail: 300 * 256, bfree: 320 * 256 });
  let now = 1000, walks = 0;
  const server = deploymentKind => new ServerResources({ dataDir: root, downloadDir: downloads, deploymentKind, statfs, now: () => now, sizeOf: async dir => { walks++; return dataSize(dir); } });
  for (const kind of ['systemd', 'unknown']) assert.equal(await server(kind).updateSpace(), null);
  const docker = server('docker'), before = await docker.updateSpace();
  assert.equal(before.freeBytes, 300 * MB); assert.equal(before.installerBytes, kept * MB);
  // Old setup files leave while the page is open: until the next walk both numbers are the ones from before.
  rmSync(join(downloads, 'Multitap-1.0.7-windows-x64.exe')); walks = 0; now += 59000;
  assert.deepEqual(await docker.updateSpace(), before); assert.equal(walks, 0);
  now += 2000;
  assert.deepEqual(await docker.updateSpace(), { ...before, installerBytes: (kept - 4) * MB }); assert.equal(walks, 1);
  assert.equal(await docker.dataBytes(), await dataSize(root)); assert.equal(walks, 1, 'the page shows the size of the same walk');
  // A disk or a folder that cannot be read says nothing.
  assert.equal(await new ServerResources({ dataDir: root, downloadDir: downloads, deploymentKind: 'docker', statfs: async () => { throw Error('EIO'); } }).updateSpace(), null);
  assert.equal(await new ServerResources({ dataDir: root, downloadDir: downloads, deploymentKind: 'docker', statfs, sizeOf: async () => null }).updateSpace(), null);
});

test('server-info carries the numbers while the next update would not fit, and only then', async t => {
  const { root, downloads } = data(t), store = new Store(':memory:'), vault = new Vault(randomBytes(32)), token = newToken(); let free = 0;
  store.addUser({ name: 'admin', passwordHash: 'fixture', role: 'admin' });
  store.createSession(store.findUser('admin'), tokenHash(token), Date.now(), 3600000, 'admin');
  const server = await buildServer({ store, vault, publicOrigin: 'https://space.invalid', deploymentKind: 'docker', dataDir: root, downloadDir: downloads,
    resourceOptions: { statfs: async () => ({ bsize: 4096, blocks: 4000 * 256, bavail: free * 256, bfree: free * 256 }) }, logger: { error: value => assert.fail(value) } });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { await new Promise(resolve => server.close(resolve)); store.close(); });
  const info = async () => (await fetch(`http://127.0.0.1:${server.address().port}/api/v1/admin/server-info`, { headers: { Cookie: '__Secure-multitap-admin=' + token } })).json();
  free = 440; const short = await info();
  assert.equal(short.service, 'multitap-broker'); assert.equal(short.updateSpace.freeBytes, 440 * MB); assert.equal(short.updateSpace.installerBytes, kept * MB);
  assert.ok(short.updateSpace.neededBytes > 447 * MB && short.updateSpace.neededBytes < 448 * MB, String(short.updateSpace.neededBytes));
  free = 448; const enough = await info();
  assert.equal(enough.service, 'multitap-broker'); assert.equal(enough.updateSpace, undefined);
});
