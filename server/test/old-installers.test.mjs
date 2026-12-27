// The setup files that have left the download list (src/download-bundle.mjs): the running server removes them once it
// answers, a small piece at a time, and nothing it was not told to. The start that writes them down is in
// download-bundle.test.mjs.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createServer } from 'node:http';
import { mkdtemp, mkdir, writeFile, readFile, readdir, rm, link } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import * as downloadBundle from '../src/download-bundle.mjs';
import { downloadRoutes } from '../src/downloads.mjs';

const body = Buffer.from('MZ isolated setup file fixture, not an executable');
const row = (i, bytes = body, product = 'client') => ({ product, version: `0.9.${i}`, filename: `Multitap${product === 'host' ? '-Host' : ''}-0.9.${i}-windows-x64.exe`, size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex') });
async function volume(t, { listed, leaving }) {
  const root = await mkdtemp(join(tmpdir(), 'multitap-old-installers-')), downloads = join(root, 'downloads');
  t.after(() => rm(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }));
  await mkdir(downloads);
  for (const entry of [...listed, ...leaving]) await writeFile(join(downloads, entry.filename), entry.bytes ?? body);
  const plain = list => JSON.stringify(list.map(({ bytes, ...entry }) => entry));
  await writeFile(join(downloads, 'releases.json'), plain(listed));
  await writeFile(join(downloads, '.leaving-installers.json'), `{"schema":1,"files":${plain(leaving)}}`);
  return { root, downloads, at: name => join(downloads, name), names: async () => (await readdir(downloads)).filter(name => /\.(exe|txt)$/.test(name)).sort() };
}

test('what was written down goes, and the server answers after every 64 KB of it; a file that is not the one noted stays', async t => {
  const large = Buffer.alloc(5 * 65536, 'x'), leaving = [{ ...row(1, large), bytes: large }, row(2), row(3), row(4), row(5), row(6, body, 'host')], listed = [row(20), row(21)];
  const v = await volume(t, { listed, leaving }), list = await readFile(v.at('releases.json'));
  // Somebody else's: other content of the same size, another size, one that is linked elsewhere too; and what nobody wrote down.
  await writeFile(v.at(row(2).filename), Buffer.alloc(body.length, 'y')); await writeFile(v.at(row(3).filename), 'short'); await link(v.at(row(4).filename), join(v.root, 'another name'));
  await writeFile(v.at('Multitap-7.7.7-windows-x64.exe'), body); await writeFile(v.at('mine.txt'), 'mine');
  const route = downloadRoutes(v.downloads), server = createServer((req, res) => void route(req, res, new URL(req.url, 'http://localhost').pathname));
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve)); t.after(() => { server.closeAllConnections(); return new Promise(resolve => server.close(resolve)); });
  let answers = 0;
  const result = await downloadBundle.removeLeaving(v.downloads, { rest: async () => {
    const response = await fetch(`http://127.0.0.1:${server.address().port}/downloads/${row(21).filename}`);
    assert.equal(response.status, 200); assert.deepEqual(Buffer.from(await response.arrayBuffer()), body); answers++;
  } });
  assert.deepEqual(result, { files: 3, bytes: large.length + 2 * body.length, left: 3 });
  assert.equal(answers, 5 + 1 + 1 + 1, 'the five pieces of the large one, and each small one that was read');
  assert.deepEqual(await v.names(), [row(2), row(20), row(21), row(3), row(4)].map(entry => entry.filename).concat('Multitap-7.7.7-windows-x64.exe', 'mine.txt').sort());
  assert.deepEqual(await readFile(v.at('releases.json')), list);
  // What is gone already is nothing to say.
  assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 3 });
});

test('nothing goes that the list names, that is no plain setup file name, or while the list cannot be read', async t => {
  const v = await volume(t, { listed: [row(20), row(21)], leaving: [row(1)] }), note = files => writeFile(v.at('.leaving-installers.json'), JSON.stringify({ schema: 1, files })), all = await v.names();
  await writeFile(join(v.root, row(9).filename), body);
  await note([row(20), { ...row(9), filename: '../' + row(9).filename }, null, 'x']);
  assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 0 });
  await note([row(1)]);
  for (const text of ['{', '[{"filename":1}]']) { await writeFile(v.at('releases.json'), text); assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 1 }); }
  await rm(v.at('releases.json')); assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 1 });
  assert.deepEqual(await v.names(), all); assert.ok((await readdir(v.root)).includes(row(9).filename));
  for (const text of ['', '{"schema":2,"files":[]}', '{"schema":1}']) { await writeFile(v.at('.leaving-installers.json'), text); assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 0 }); }
  await rm(v.at('.leaving-installers.json')); assert.deepEqual(await downloadBundle.removeLeaving(v.downloads), { files: 0, bytes: 0, left: 0 });
});

test('nothing goes while somebody holds the lock of the folder, not even the file that is being read when they take it; the rest goes by itself afterwards', async t => {
  const v = await volume(t, { listed: [row(20)], leaving: [row(1), row(2), row(3)] }), all = await v.names(), lock = () => writeFile(v.at('.publish.lock'), '');
  let pieces = 0; const seen = [];
  await lock();
  const result = await downloadBundle.removeLeaving(v.downloads, { rest: async () => { if (++pieces === 1) await lock(); }, wait: async () => {
    seen.push(await v.names());
    if (seen.length === 5) await writeFile(v.at('releases.json'), JSON.stringify([row(20), row(2)])); // A publication has named one of them.
    if (seen.length % 3 === 0) await rm(v.at('.publish.lock'));
  } });
  assert.deepEqual(result, { files: 2, bytes: 2 * body.length, left: 0 });
  assert.deepEqual(seen, Array(6).fill(all)); assert.equal(pieces, 3, 'the first file is read again once it is free, the one that is listed now is not read');
  assert.deepEqual(await v.names(), [row(2).filename, row(20).filename].sort());
});

test('the real server answers first, then removes them and says so in one line of its log', { timeout: 60000 }, async t => {
  const v = await volume(t, { listed: [row(20)], leaving: [row(1), row(2), row(1, body, 'host')] });
  await writeFile(v.at(row(2).filename), 'another file');
  const probe = createServer(); await new Promise(resolve => probe.listen(0, '127.0.0.1', resolve)); const { port } = probe.address(); await new Promise(resolve => probe.close(resolve));
  const env = { PATH: process.env.PATH, SystemRoot: process.env.SystemRoot, MULTITAP_DEPLOYMENT_KIND: 'docker', MULTITAP_DATA_DIR: v.root, MULTITAP_HOST: '127.0.0.1', MULTITAP_PORT: String(port),
    MULTITAP_PUBLISHED_PORT: '0.0.0.0:' + port, MULTITAP_HTTP_ORIGIN: 'http://127.0.0.1:' + port, MULTITAP_ALLOW_INSECURE_HTTP: '1', MULTITAP_TLS_MODE: 'proxy', MULTITAP_DOCKER_UPDATE_FEED: 'off' };
  const server = spawn(process.execPath, [fileURLToPath(new URL('../src/index.mjs', import.meta.url))], { env, stdio: ['ignore', 'pipe', 'pipe'] }), stopped = new Promise(resolve => server.once('exit', resolve));
  let output = ''; server.stdout.on('data', chunk => { output += chunk; }); server.stderr.on('data', chunk => { output += chunk; });
  const says = async text => { for (const end = Date.now() + 15000; !output.includes(text);) { assert.ok(Date.now() < end && server.exitCode === null, `the server never said ${text}:\n` + output); await new Promise(resolve => setTimeout(resolve, 20)); } };
  try {
    await says('"listeners"'); await says('"old_installers_removed"');
    const lines = output.split('\n').filter(line => line.startsWith('{')).map(line => JSON.parse(line));
    assert.ok(lines.findIndex(line => line.listeners) < lines.findIndex(line => line.event === 'old_installers_removed'));
    assert.deepEqual(lines.filter(line => line.event === 'old_installers_removed'), [{ service: 'multitap-broker', event: 'old_installers_removed', files: 2, bytes: 2 * body.length, left: 1 }]);
    assert.deepEqual(await v.names(), [row(2).filename, row(20).filename].sort());
    const kept = await fetch(`http://127.0.0.1:${port}/downloads/${row(20).filename}`);
    assert.equal(kept.status, 200); assert.deepEqual(Buffer.from(await kept.arrayBuffer()), body);
  } finally { server.kill(); await stopped; } // Before its folder goes.
});
