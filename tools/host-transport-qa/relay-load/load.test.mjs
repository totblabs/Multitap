import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

function run(...args) {
  return spawnSync(process.execPath, [join(import.meta.dirname, 'load.mjs'), ...args],
    { timeout: 35000, windowsHide: true, encoding: 'utf8' });
}

test('only bounded local runs are supported, with no input address or arbitrary previous path', () => {
  for (const args of [
    ['--sessions=51', '--seconds=900'],
    ['--sessions=30', '--seconds=900'],
    ['--sessions=50', '--seconds=900', '--previous=../outside'],
    ['--sessions=2', '--seconds=12', '--address=example.invalid'],
    ['--sessions=2', '--seconds=12', '--sessions=30'],
  ]) assert.equal(run(...args).status, 2);
});

test('two separate streams survive a cut, exchange fresh frames and inputs, then drain', () => {
  const trial = run('--sessions=2', '--seconds=12');
  assert.equal(trial.status, 0, 'local peer trial failed');
  const { run: key } = JSON.parse(trial.stdout.trim().split(/\r?\n/).at(-1));
  assert.match(key, /^run-2-\d{13}-[a-zA-Z0-9_-]{6}$/);
  const reportPath = join(import.meta.dirname, '../../../.artifacts/quality/relay-load', key);
  const raw = readFileSync(join(reportPath, 'report.json'), 'utf8');
  const events = readFileSync(join(reportPath, 'events.jsonl'), 'utf8');
  for (const value of [raw, events, trial.stdout]) {
    assert.ok(!/authorization|bearer |token|ws:\/\/|https?:\/\//i.test(value), 'unexpected wire data');
  }
  const r = JSON.parse(raw);
  assert.equal(r.status, 'passed');
  assert.equal(r.sessions, 2);
  assert.equal(r.framesSent, r.framesReceived);
  assert.ok(r.framesSent > 900);
  assert.equal(r.outageMs >= 3000, true);
  assert.ok(r.cleanup.elapsedMs >= 0);
  assert.deepEqual(r.peerIndex.map(p => [p.index, p.inputs, p.starts, p.resets]), [[1,2,1,1],[2,2,1,1]]);
  assert.ok(r.peerIndex.every(p => p.sent === p.received && p.firstMs.length === 2));
  assert.ok(r.broker.samples > 0 && r.broker.queueSamples >= r.broker.samples);
  const rows = events.trim().split('\n').map(s => JSON.parse(s));
  assert.equal(rows.filter(row => row.event === 'cleanup').length, 1);
  assert.ok(rows.every((row, i) => i === 0 || row.ms >= rows[i-1].ms));
});
