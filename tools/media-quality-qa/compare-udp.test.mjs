import assert from 'node:assert/strict';
import test from 'node:test';
import { compareRuns } from './compare-udp.mjs';

const header = 'link,seed,firstUs,earlyMaxGapUs,earlyHitches,earlyLost,earlyP95Ms,earlyMbps,lateHitches,lateLost,lateP95Ms,lateMbps,endMbps,allHitches,stalls,fallbacks';
const rows = ['narrow', 'medium', 'wide', 'fast', 'long-rtt', 'dip'].flatMap(link =>
  Array.from({ length: 10 }, (_, i) => `${link},${24301 + 7919 * i},120000,100000,1,3,4,6.5,5,10,24,19,20,6,0,0`));
const csv = data => [header, ...data, ''].join('\r\n');
const base = csv(rows);
const change = (index, values) => rows.map((row, i) => {
  if (i !== index) return row;
  const fields = row.split(',');
  for (const [name, value] of Object.entries(values)) fields[header.split(',').indexOf(name)] = value;
  return fields.join(',');
});

test('compare matching seeds, separate startup and sustained results, retain worst regression', () => {
  const after = change(0, { earlyHitches: 0, lateHitches: 8, allHitches: 8 }).reverse();
  const result = compareRuns(base, csv(after));
  assert.deepEqual(result.narrow.earlyHitches, [10, 9]);
  assert.deepEqual(result.narrow.lateHitches, [50, 53]);
  assert.deepEqual(result.narrow.worstIncrease, { seed: 24301, before: 5, after: 8 });
  assert.equal(result.fast.worstIncrease, null);
});

test('a missing, duplicated, unknown or malformed run invalidates the comparison', () => {
  for (const invalid of [rows.slice(1), [...rows, rows[0]], change(2, { seed: 1 }), change(3, { link: 'other' }),
    change(4, { earlyMbps: '' }), change(1, { earlyLost: -1 }), change(2, { lateP95Ms: 'NaN' }),
    change(1, { lateHitches: 0.2 }), change(0, { firstUs: 0 })]) {
    assert.throws(() => compareRuns(base, csv(invalid)));
  }
  assert.throws(() => compareRuns(base.replace('earlyLost', 'lost'), base));
});

test('distinguish recovery from the mean over the last two minutes', () => {
  const dip = compareRuns(base, csv(change(50, { endMbps: 8, lateMbps: 20, lateLost: 30 }))).dip;
  assert.deepEqual(dip.endMbps, [20, 18.8]);
  assert.deepEqual(dip.lateMbps, [19, 19.1]);
  assert.deepEqual(dip.lateLost, [100, 120]);
  assert.deepEqual(dip.worstRecovery, { seed: 24301, before: 20, after: 8, ratio: 0.4 });
  const delayed = compareRuns(base, csv(change(1, { firstUs: 120001 }))).narrow;
  assert.equal(delayed.slowerFirstPictures, 1);
  assert.equal(delayed.worstRecovery, null);
});

test('startup pairs all sixty seeds on each link and reports early and late regressions separately', () => {
  const seeds = [[10, 0x5eed, 7919], [10, 0x39f7d, 7919], [40, 0xfabcd, 7907]]
    .flatMap(([count, start, step]) => Array.from({ length: count }, (_, i) => start + step * i));
  const runs = ['narrow', 'rise'].flatMap(link => seeds.map(seed =>
    [link, seed, 120000, 100000, 1, 3, 4, 6.5, 5, 10, 24, 19, 20, 6, 0, 0].join(',')));
  const before = csv(runs);
  const after = runs.map((row, i) => i < 30 ? row.replace(',1,3,', ',2,3,') : row);
  const { narrow, rise } = compareRuns(before, csv(after.reverse()), true);
  assert.deepEqual(narrow.earlyHitches, [60, 90]);
  assert.deepEqual(narrow.earlyHitchesMedian, [1, 1.5]);
  assert.deepEqual(narrow.worstEarlyIncrease, { seed: seeds[0], before: 1, after: 2 });
  assert.equal(narrow.worstIncrease, null);
  assert.equal(rise.worstEarlyIncrease, null);
  assert.throws(() => compareRuns(before, csv(runs.slice(1)), true));
  assert.throws(() => compareRuns(base, base, true));
  assert.throws(() => compareRuns(before, before));
});
