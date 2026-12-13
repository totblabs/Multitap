import assert from 'node:assert/strict';
import { test } from 'node:test';
import { frameRateReport } from './frame-rate-report.mjs';

const time = '2026-12-13T10:44:16.326Z';
const line = values => JSON.stringify({ time, event: 'hostAction', values, detail: 'private' });

test('packed decision includes a high-bit burst and a pacing reduction', () => {
  const error = (90 | (113 << 8) | (66 << 16) | (177 << 24)) >>> 0;
  const first = line({ action: 200, stage: 254, error });
  const second = line({ action: 200, stage: 254, error: 0x7c747171 });
  const report = frameRateReport(['\uFEFF' + first + '\r\n', second]);
  assert.deepEqual(report.rates, [
    { time, told: 90, paced: 113, sustained: 66, fastestFour: 177 },
    { time, told: 113, paced: 113, sustained: 116, fastestFour: 124 }
  ]);
  assert.equal(report.unreadable, 0);
});

test('a backoff row may cover several steps, and a fallback is not a measurement', () => {
  const report = frameRateReport([[
    line({ action: 278, expected: 39238, stale: 18, items: 2 }),
    line({ action: 278, expected: 98340, stale: 23 }),
    line({ action: 279, stage: 3, expected: 0 }),
    line({ action: 279, stage: 2, expected: 113 })
  ].join('\n')]);
  assert.deepEqual(report.backoffs.map(v => v.steps), [3, 1]);
  assert.deepEqual(report.limits, [
    { time, stage: 3, measured: null, advertised: 60 },
    { time, stage: 2, measured: 113, advertised: 113 }
  ]);
});

test('damaged evidence is counted and no free text is exported', () => {
  const report = frameRateReport([[
    'private', 'null', line({ action: 200, stage: 1 }),
    line({ action: 200, stage: 254, error: -1 }),
    line({ action: 200, stage: 254, error: 2 ** 32 }),
    line({ action: 279, stage: 2, expected: 'private' }),
    line({ action: 278, expected: 60000, stale: 'private' }),
    line({ action: 278, expected: 12000, stale: 14, extra: 'private' })
  ].join('\n')]);
  assert.equal(report.unreadable, 5);
  assert.equal(report.backoffs.length, 1);
  assert.equal(JSON.stringify(report).includes('private'), false);
});
