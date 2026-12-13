import test from 'node:test';
import assert from 'node:assert/strict';
import { analyze } from './resource-report.mjs';

const MiB = 1048576;
const start = Date.UTC(2026, 0, 1);
const clock = n => new Date(start + n * 60000).toISOString();
const make = (n, changes = {}) => ({
  sample: n, seconds: n * 60, utc: clock(n), service: 'Running',
  processes: [{ role: 'service', started: clock(0), pid: 42, threads: 12,
    privateBytes: 128 * MiB, handles: 100, cpu100ns: n * 60000000, ...changes }]
});
const rows = callback => Array.from({ length: 1441 }, (_, n) => callback(n));
const report = items => analyze(items.map(item => JSON.stringify(item)).join('\r\n'));

test('a reboot or PID reuse does not join counters across sessions', () => {
  const result = report(rows(n => n < 600 ? make(n) : make(n, { started: clock(600), handles: 300 })));
  assert.equal(result.segments.length, 2);
  assert.equal(result.segments[0].cpuCoresMean, .1);
  for (const item of result.segments) assert.equal(item.growth, null);
  assert.equal(result.idlePeriodsVerified, false);
});

test('the two windows skip warmup and report growth only above both thresholds', () => {
  const result = report(rows(n => make(n, n < 60 ? { privateBytes: 900 * MiB } :
    n >= 1320 ? { privateBytes: 193 * MiB, handles: 121 } : {})));
  const [s] = result.segments;
  assert.equal(s.early.privateBytes, 128 * MiB);
  assert.equal(s.late.samples, 120);
  assert.deepEqual(s.growth, { bytes: 65 * MiB, handles: 21, checkMemory: true, checkHandles: true });
  const equal = report(rows(n => make(n, n < 1320 ? { handles: 300 } : { privateBytes: 192 * MiB, handles: 330 })));
  assert.equal(equal.segments[0].growth.checkMemory, false);
  assert.equal(equal.segments[0].growth.checkHandles, false);
});

test('a short run, interrupted collection or failed sample cannot supply a full comparison', () => {
  const data = rows(n => make(n));
  assert.equal(report(data.slice(0, -1)).segments[0].growth, null);
  data[984].error = 'sample_failed';
  data[610].service = 'Stopped';
  data.splice(200, 1);
  const result = report(data);
  assert.deepEqual(result.missed, [984]);
  assert.deepEqual(result.serviceDown, [610]);
  assert.equal(result.gaps, 1);
  assert.equal(result.segments[0].growth, null);
});

test('bad counters, duplicate processes and time reversals are rejected', () => {
  const duplicate = make(1);
  duplicate.processes.push(duplicate.processes[0]);
  for (const broken of [[make(1), make(0)], [make(0, { handles: -1 })], [duplicate],
    [make(1), make(2, { cpu100ns: 0 })]]) assert.throws(() => report(broken));
});
