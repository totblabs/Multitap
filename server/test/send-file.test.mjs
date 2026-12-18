import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createServer, request } from 'node:http';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { sendFile } from '../src/send-file.mjs';

// 백업 내려받기: the administrator cancels it, or the connection drops.
test('A file download that is cancelled closes the file; a complete one arrives whole', async t => {
  const directory = await mkdtemp(join(tmpdir(), 'multitap-send-')), path = join(directory, 'backup.bin'), size = 40 * 1024 * 1024;
  await writeFile(path, Buffer.alloc(size, 7));
  const files = [];
  const server = createServer((_req, res) => { res.writeHead(200, { 'Content-Length': size }); files.push(sendFile(res, path)); });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => { server.closeAllConnections(); await new Promise(resolve => server.close(resolve)); await rm(directory, { recursive: true, force: true }); });
  const url = `http://127.0.0.1:${server.address().port}/`;
  await new Promise((resolve, reject) => { const req = request(url, res => { res.once('data', () => { res.destroy(); resolve(); }); }); req.once('error', reject); req.end(); });
  for (let i = 0; i < 300 && !files[0].closed; i++) await new Promise(resolve => setTimeout(resolve, 10));
  assert.equal(files[0].closed, true, 'the file is not left open');
  const whole = Buffer.from(await (await fetch(url)).arrayBuffer());
  assert.equal(whole.length, size); assert.equal(whole.every(value => value === 7), true);
});
