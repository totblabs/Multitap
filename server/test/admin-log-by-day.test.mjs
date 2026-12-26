// 기록 › 관리 작업 reads the kept records by day and in pages. DOM behaviour with the shared harness, not a browser.
import test from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin, ownerFixture } from './admin-ui-harness.mjs';

const day = 86400000;
const dayText = ms => { const d = new Date(ms), pad = n => String(n).padStart(2, '0'); return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`; };
const noon = days => { const d = new Date(); return new Date(d.getFullYear(), d.getMonth(), d.getDate() - days, 12).getTime(); };

// 450 records of ordinary work over 90 days, five a day, and what the inventory brings: the newest 100 and the stops of Windows.
async function open(t, suffix, extra = []) {
  const { user, inventory } = ownerFixture();
  const rows = Array.from({ length: 450 }, (_, n) => ({ id: 1000 - n, created_at: noon(Math.floor(n / 5)) - (n % 5) * 60000, event: 'user_updated', actor: user.id, subject: user.id }));
  const audit = [...rows, ...extra].sort((a, b) => b.created_at - a.created_at);
  inventory.audit = [...rows.slice(0, 100), ...extra.filter(row => row.event === 'windows_stopped')];
  const f = await loadAdmin(t, suffix, user, inventory, { monitor: { audit } });
  f.navigate('log/admin'); await f.settle();
  const content = f.content, shown = () => [...content.querySelectorAll('.log-board tbody tr[data-entry]')];
  const field = key => content.querySelector(`[data-focus=admin-${key}]`), more = () => field('more');
  const lookUp = async () => { f.click(content.querySelector('.query-box'), '조회'); await f.settle(); };
  const pick = async values => { for (const [key, value] of Object.entries(values)) f.change(field(key), value); await lookUp(); };
  const search = async text => { const node = field('search'); node.value = text; node.dispatchEvent(new f.window.Event('input')); await lookUp(); };
  const reads = () => f.requests.filter(url => url.includes('/admin/audit/'));
  return { ...f, rows, shown, field, more, pick, search, lookUp, reads, bar: () => content.querySelector('.result-bar') };
}

test('관리 작업 goes back from the newest record to the oldest one kept, a page at a time', async t => {
  const f = await open(t, 'log-pages');
  assert.equal(f.shown().length, 200, 'more than the 100 the inventory brings'); assert.equal(f.bar().querySelector('strong').textContent, '200건');
  assert.doesNotMatch(f.bar().textContent, /총/, 'what was read so far is no total'); assert.match(f.bar().textContent, /더 보기/);
  assert.equal(f.more().textContent, '더 보기'); f.click(f.content, '더 보기');
  assert.equal(f.more().hasAttribute('disabled'), true, 'one read at a time'); await f.settle();
  assert.equal(f.shown().length, 400); f.click(f.content, '더 보기'); await f.settle();
  assert.equal(f.shown().length, 450); assert.equal(f.more(), null); assert.match(f.bar().textContent, /총 450건/);
  assert.deepEqual(f.shown().map(row => row.getAttribute('data-entry')), f.rows.map(row => 'audit:' + row.id), 'each once, in order');
  assert.deepEqual(f.writes, []);
});

test('관리 작업 shows the records of the chosen days, as this browser has them', async t => {
  const f = await open(t, 'log-days');
  const before = f.reads().length;
  f.change(f.field('from'), dayText(noon(61))); f.change(f.field('to'), dayText(noon(60)));
  assert.equal(f.shown().length, 200, 'a changed condition waits for 조회'); assert.equal(f.reads().length, before);
  await f.lookUp();
  assert.deepEqual(f.shown().map(row => row.getAttribute('data-entry')), f.rows.slice(300, 310).map(row => 'audit:' + row.id));
  assert.match(f.bar().textContent, /총 10건/); assert.equal(f.more(), null);
  assert.equal(f.field('from').value, dayText(noon(61))); assert.equal(f.field('to').value, dayText(noon(60)));
  // One end alone, and the two the wrong way round.
  await f.pick({ from: '', to: dayText(noon(88)) }); assert.equal(f.shown().length, 10);
  await f.pick({ from: dayText(noon(0)), to: dayText(noon(1)) }); assert.equal(f.shown().length, 10); assert.equal(f.field('from').value, dayText(noon(1)));
  // Days without a record are not "nothing was ever recorded", and 초기화 goes back to the newest.
  await f.pick({ from: dayText(noon(200)), to: dayText(noon(190)) });
  assert.match(f.content.querySelector('#log-panel .empty').textContent, /조건에 맞는 기록이 없어요/);
  f.click(f.content.querySelector('.query-box'), '초기화'); await f.settle();
  assert.equal(f.shown().length, 200); assert.equal(f.field('from').value, '');
});

test('A search in 관리 작업 does not say that there is nothing while older records were not read', async t => {
  const stop = { id: 5, created_at: noon(80), event: 'windows_stopped', actor: 'host-1', subject: 'pve-149:46520:silent::::' };
  const old = { id: 4, created_at: noon(85), event: 'clipboard_policy_changed', actor: 'fixture-owner', subject: 'fixture-owner:pve-149' };
  const f = await open(t, 'log-search', [stop, old]), titles = () => f.shown().map(row => row.querySelector('td.col-event').textContent);
  // The stops of Windows come with the inventory from months back: the guide says to search for them.
  assert.ok(!titles().includes('Windows가 정상 종료 없이 꺼짐'), 'the list itself has no gap in it');
  await f.search('정상 종료 없이'); assert.deepEqual(titles(), ['Windows가 정상 종료 없이 꺼짐']);
  await f.search('클립보드');
  assert.match(f.content.querySelector('#log-panel .empty').textContent, /여기까지는 조건에 맞는 기록이 없어요/);
  f.click(f.content, '더 보기'); await f.settle(); f.click(f.content, '더 보기'); await f.settle();
  assert.deepEqual(titles(), ['클립보드 권한 변경']); assert.equal(f.more(), null);
  await f.search('없는 말'); assert.match(f.content.querySelector('#log-panel .empty').textContent, /^조건에 맞는 기록이 없어요/);
});

test('A search within chosen days looks through the pages already read; other days start again from the newest', async t => {
  const old = { id: 4, created_at: noon(85), event: 'clipboard_policy_changed', actor: 'fixture-owner', subject: 'fixture-owner:pve-149' };
  const f = await open(t, 'log-days-search', [old]);
  await f.pick({ from: dayText(noon(88)) });
  f.click(f.content, '더 보기'); await f.settle(); f.click(f.content, '더 보기'); await f.settle();
  assert.equal(f.shown().length, 446); assert.equal(f.more(), null);
  const before = f.reads().length;
  await f.search('클립보드'); assert.equal(f.shown().length, 1); assert.match(f.bar().textContent, /총 1건/);
  assert.equal(f.reads().length, before, 'all of these days is here already');
  await f.search(''); await f.pick({ from: '' }); assert.equal(f.shown().length, 200, 'one page, not as many as the days before had');
});

test('A page of 관리 작업 that could not be read says so and is read again', async t => {
  const { user, inventory } = ownerFixture();
  inventory.audit = Array.from({ length: 250 }, (_, n) => ({ id: 500 - n, created_at: noon(0) - n * 60000, event: 'user_updated', actor: user.id, subject: user.id }));
  let broken = /\/audit\//;
  const f = await loadAdmin(t, 'log-broken', user, inventory, { respond: async url => broken?.test(url) ? { ok: false, status: 500, json: async () => ({ error: { code: 'internal_error' } }) } : null });
  const panel = () => f.content.querySelector('#log-panel'), rows = () => panel().querySelectorAll('.log-board tbody tr[data-entry]').length;
  f.navigate('log/admin'); await f.settle();
  assert.match(panel().textContent, /관리 기록을 불러오지 못했어요/); assert.equal(panel().querySelector('.log-board'), null);
  broken = /\/page\/2$/; f.click(panel(), '다시 시도'); await f.settle();
  assert.equal(rows(), 200); f.click(panel(), '더 보기'); await f.settle();
  assert.equal(rows(), 200, 'what was read stays'); assert.match(panel().textContent, /관리 기록을 불러오지 못했어요/);
  broken = null; f.click(panel(), '다시 시도'); await f.settle();
  assert.equal(rows(), 250); assert.doesNotMatch(panel().textContent, /불러오지 못했어요/);
});
