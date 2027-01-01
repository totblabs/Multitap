import test from 'node:test'; import assert from 'node:assert/strict'; import { growth, samplesOf } from './soak-growth.mjs';
const head = 'time,what,privateMB,handles,threads,gdi,user,count';
const one = [3.4, 250, 3, 7, 5, 1], two = [89.6, 664, 29, 14, 12, 2], starting = [6.9, 514, 8, 14, 10, 2];
const file = rows => samplesOf([head, ...rows.flatMap(([at, what, r]) => [[at, what, ...r].join(',')])].join('\r\n'));
const workers = pattern => file([...pattern].map((c, i) => [i, 'host-workers', c === '1' ? one : c === 's' ? starting : two]));
// the minutes of run 53108988971: 5 of the last 10 samples fell into a connection
const chance = '122111111212122111211111211211222112112122';
test('samples that fall into a connection by chance are no growth', () => {
  const r = growth(workers(chance.slice(0, 31) + '2112s1s121'.slice(0, 11)), 415); assert.deepEqual(r.grew, []); assert.deepEqual(r.growth['host-workers'].handles, [250, 250]); });
test('a process that stays behind is growth', () => { const r = growth(workers('1'.repeat(25) + '2'.repeat(17))); assert.ok(r.grew.includes('host-workers processes 1 -> 2'), JSON.stringify(r.grew)); });
test('the process that always stays may not grow either', () => {
  const r = growth(file([...chance].map((c, i) => [i, 'host-workers', c === '1' ? [3.4 + i, 250 + 10 * i, 3, 7, 5, 1] : two]))); assert.ok(r.grew.some(x => /^host-workers handles /.test(x)), JSON.stringify(r.grew)); });
test('the service and the other programs are compared as before', () => {
  const rows = (what, grow) => [...Array(42).keys()].map(i => [i, what, [14, 450 + grow * i, 19, 0, 0, 1]]);
  assert.deepEqual(growth(file(rows('host-service', 0))).grew, []); assert.match(growth(file(rows('host-service', 20))).grew[0], /^host-service handles /);
  assert.deepEqual(growth(file(rows('dwm', 20)), 415).grew, []); assert.match(growth(file(rows('dwm', 20)), 0).grew[0], /^dwm handles /); });
test('a short run says nothing', () => assert.deepEqual(growth(workers('1'.repeat(20) + '2'.repeat(19))), { growth: {}, grew: [] }));
