// 업데이트 › 서버 자동 업데이트 (server-auto-update-v1): the switch, the one line that says where it stands, and its records.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin } from './admin-ui-harness.mjs';

const user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const inventory = () => ({ users: [user], desktops: [], assignments: [], audit: [], proxmox: { configured: true } });
const off = { protocol: 'server-auto-update-v1', enabled: false, state: 'off' };
const on = extra => ({ protocol: 'server-auto-update-v1', enabled: true, idleMs: 300000, settleMs: 1800000, state: 'current', ...extra });
const offText = '켜 두면 새 버전이 나왔을 때 아무도 연결하지 않은 시간에 서버가 스스로 업데이트해요. 하루 동안 그런 때가 없으면 연결 중에도 해요.';
const update = (auto, extra) => ({ state: 'current', feedConfigured: true, applySupported: true, channel: 'docker-console-update', latest: { version: '1.2.106', releasedAt: '2026-12-25T10:00:00.000Z', changelog: '변경' }, releaseId: 'a'.repeat(64), ...(auto ? { auto } : {}), ...extra });
// The page over a server whose update answers with `f.update`; `f.put` is what a press of the switch gets.
async function page(t, name, first, put = null, data = inventory()) {
  const s = { update: first, put, reads: 0 };
  const f = await loadAdmin(t, name, user, data, { deploymentKind: 'docker', respond: (url, options) => {
    if (url.endsWith('/server-update/auto') && options.method === 'PUT') return s.put(JSON.parse(options.body));
    if (url.endsWith('/server-info')) { s.reads++; return { ok: true, status: 200, json: async () => ({ service: 'multitap-broker', version: '1.2.106', deployment: { kind: 'docker', configured: true }, update: s.update, checkedAt: '2026-12-25T10:00:00.000Z' }) }; }
    return null;
  } });
  f.navigate('updates'); await f.settle();
  return Object.assign(s, { f, row: () => [...f.content.querySelectorAll('.server-current .row-line')].find(node => node.querySelector('strong').textContent === '서버 자동 업데이트'), input: () => s.row().querySelector('input[data-server-auto-update]'), line: () => s.row().querySelector('small').textContent });
}
const ok = value => ({ ok: true, status: 200, json: async () => value });
const presses = f => f.writes.filter(value => value.path.endsWith('/server-update/auto')).map(value => value.data);

test('the switch is off at first with what it would do; a press asks the server once and the page follows what begins', async t => {
  const s = await page(t, 'server-auto-update-ui', update(off));
  s.put = body => { const auto = body.enabled ? on({ state: 'updating', version: '1.2.107' }) : off; s.update = body.enabled ? update(auto, { state: 'verifying', operationId: 'o' }) : update(auto); return ok(auto); };
  assert.equal(s.line(), offText);
  assert.equal(s.input().getAttribute('role'), 'switch'); assert.equal(s.input().getAttribute('aria-label'), '서버 자동 업데이트'); assert.equal(s.input().hasAttribute('checked'), false);
  assert.deepEqual(presses(s.f), [], 'looking at the page asks nothing');
  const reads = s.reads; s.f.change(s.input(), true); await s.f.settle();
  assert.deepEqual(presses(s.f), [{ enabled: true }]); assert.equal(s.input().checked, true); assert.equal(s.line(), '업데이트하고 있어요.');
  // Nobody was connected, so it began at once: the page reads the server again and shows the progress, as after a press of 업데이트.
  assert.ok(s.reads > reads); assert.ok(s.f.content.querySelector('.server-release progress'));
  s.f.change(s.input(), false); await s.f.settle();
  assert.deepEqual(presses(s.f), [{ enabled: true }, { enabled: false }]); assert.equal(s.input().hasAttribute('checked'), false); assert.equal(s.line(), offText);
});

test('a refusal leaves the switch as it was and is said; a server without the switch, or without a way to update here, shows none', async t => {
  const s = await page(t, 'server-auto-update-refused', update(off), () => ({ ok: false, status: 503, json: async () => ({ error: { code: 'server_update_unavailable', message: 'server_update_unavailable' } }) }));
  s.f.change(s.input(), true); await s.f.settle();
  assert.equal(s.input().hasAttribute('checked'), false); assert.ok(s.f.window.document.querySelector('#notice .notice-text')?.textContent);
  assert.equal((await page(t, 'server-auto-update-absent', update(null))).row(), undefined);
  assert.equal((await page(t, 'server-auto-update-manual', update(off, { applySupported: false, channel: 'docker-release-feed' }))).row(), undefined);
  // One that was turned on and can no longer: it says so and can be turned off.
  const lost = await page(t, 'server-auto-update-lost', update(on({ state: 'unsupported' }), { applySupported: false, channel: 'docker-release-feed' }));
  assert.equal(lost.line(), '켜짐 · 지금은 이 화면에서 업데이트할 수 없어서 기다려요.'); assert.equal(lost.input().checked, true);
});

test('each state has one plain line, in Korean and in English', async () => {
  const { serverAutoText } = await import('../admin/js/system.js'), { hhmm } = await import('../admin/js/dom.js');
  const at = '2026-12-25T10:32:00.000Z', line = extra => serverAutoText(on({ version: '1.2.107', ...extra }));
  assert.equal(serverAutoText(off), offText); assert.equal(serverAutoText(undefined), offText);
  assert.equal(serverAutoText(on({ state: 'starting' })), '확인하고 있어요.'); assert.equal(serverAutoText(on()), '켜짐 · 최신 버전이에요.');
  assert.equal(line({ state: 'settling', at }), `켜짐 · 새 버전 1.2.107 · ${hhmm(at)} 이후에 업데이트해요.`);
  assert.equal(line({ state: 'waiting', inUse: true }), '켜짐 · 새 버전 1.2.107 · 연결이 모두 끝나고 5분 뒤에 업데이트해요.');
  assert.equal(line({ state: 'waiting', inUse: false }), '켜짐 · 새 버전 1.2.107 · 5분 동안 연결이 없으면 업데이트해요.');
  assert.deepEqual(['host_update', 'power', 'backup', 'access'].map(reason => line({ state: 'busy', reason }).replace('켜짐 · 새 버전 1.2.107 · ', '')), ['Host 업데이트가 끝나면 업데이트해요.', '데스크톱 전원 작업이 끝나면 업데이트해요.', '백업·복원이 끝나면 업데이트해요.', '서버 접속 설정을 바꾼 뒤에 업데이트해요.']);
  assert.equal(line({ state: 'updating' }), '업데이트하고 있어요.'); assert.equal(line({ state: 'retry', at }), `켜짐 · 새 버전 1.2.107 · 업데이트하지 못해 ${hhmm(at)}에 다시 해요.`);
  assert.equal(line({ state: 'stopped', code: 'update_health_failed' }), '멈췄어요: 1.2.107 · 새 버전이 제대로 실행되지 않아 이전 버전으로 되돌렸어요. 다음 버전이 나오거나 껐다 켜면 다시 해요.');
  for (const code of ['update_unheard_of', 'toString', undefined]) assert.equal(line({ state: 'stopped', code }), '멈췄어요: 1.2.107 · 업데이트를 완료하지 못했어요. 다음 버전이 나오거나 껐다 켜면 다시 해요.');
  assert.equal(line({ state: 'unreadable' }), '켜짐 · 새 버전을 확인하지 못했어요. 곧 다시 확인해요.');
  assert.equal(line({ state: 'stopped', code: 'went_back' }), '멈췄어요: 1.2.107 · 서버를 이전 버전으로 되돌려 두었어요. 다음 버전이 나오거나 껐다 켜면 다시 해요.');
  assert.equal(line({ state: 'person' }), '켜짐 · 마지막 업데이트가 끝나지 않아 기다려요. 업데이트 확인을 누르거나 하루가 지나면 이어서 해요.');
  // A state this page does not know, or one without the version it is about, still says something true.
  for (const state of ['settling', 'waiting', 'busy', 'retry', 'stopped', 'of-a-newer-server']) assert.equal(serverAutoText(on({ state, version: undefined })), '확인하고 있어요.', state);
  const ko = (await import('../admin/i18n/ko.js')).default, en = (await import('../admin/i18n/en.js')).default;
  const ids = Object.keys(ko).filter(id => /^system\.serverAuto|^labels\.serverUpdateCodeText\.|^labels\.eventNames\.server_auto/.test(id)); assert.equal(ids.length, 33);
  const holes = value => [...new Set(value.match(/\{[a-zA-Z]+\}/g) ?? [])].sort();
  for (const id of ids) { assert.equal(typeof en[id], 'string', id); assert.doesNotMatch(en[id], /[가-힣]/, id); assert.deepEqual(holes(en[id]), holes(ko[id]), id); }
});

test('기록: what the server did itself is under 서버 with its versions, and a stop is a failure with its reason', async () => {
  const { auditEntry, causeCell } = await import('../admin/js/timeline.js');
  const entry = (event, subject, actor = 'server') => { const { title, actor: by, detail, code, failure, codeLabel } = auditEntry({ id: 1, created_at: Date.now(), event, actor, subject }, new Map([['owner', { id: 'owner', username: 'owner' }]]), new Map()); return { title, by, detail, code, failure, codeLabel }; };
  assert.deepEqual(entry('server_auto_update_requested', '1.2.106>1.2.107'), { title: '서버 자동 업데이트 시작', by: '서버', detail: ['1.2.106 → 1.2.107'], code: undefined, failure: false, codeLabel: undefined });
  assert.deepEqual(entry('server_auto_updated', '1.2.106>1.2.107'), { title: '서버 자동 업데이트 완료', by: '서버', detail: ['1.2.106 → 1.2.107'], code: undefined, failure: false, codeLabel: undefined });
  const stopped = entry('server_auto_update_stopped', '1.2.107:update_health_failed');
  assert.deepEqual(stopped, { title: '서버 자동 업데이트 멈춤', by: '서버', detail: ['1.2.107'], code: 'update_health_failed', failure: true, codeLabel: '새 버전이 제대로 실행되지 않아 이전 버전으로 되돌렸어요.' });
  assert.equal(causeCell(stopped), stopped.codeLabel); assert.equal(entry('server_auto_update_stopped', '1.2.107:update_unheard_of').codeLabel, null);
  // Taking the server back was somebody's own doing: no failure of the day.
  const back = entry('server_auto_update_stopped', '1.2.107:went_back'); assert.deepEqual([back.failure, back.codeLabel], [false, '서버를 이전 버전으로 되돌려 두었어요.']);
  for (const [event, title] of [['server_auto_update_on', '서버 자동 업데이트 켬'], ['server_auto_update_off', '서버 자동 업데이트 끔']]) assert.deepEqual([entry(event, '', 'owner').title, entry(event, '', 'owner').by, entry(event, '', 'owner').failure], [title, 'owner', false]);
});

test('home: a new version the server takes by itself is not a thing to do now; one it stopped on is, with the reason', async t => {
  // Past the first steps (somebody has a desktop), where 홈 has its list of things to do.
  const inUse = () => ({ ...inventory(), desktops: [{ id: 'pve-101', name: 'Design-01', kind: 'vm', pve_vmid: 101, pve_node: 'node1' }], assignments: [{ username: 'owner', desktop_id: 'pve-101' }] });
  const home = async (name, value) => { const s = await page(t, name, value, null, inUse()); s.f.navigate('overview'); await s.f.settle(); const text = node => node?.textContent.replace(/\s+/g, ' ') ?? '';
    return { now: text(s.f.content.querySelector('.todo-panel > .todo-list')), later: text(s.f.content.querySelector('.todo-later')) }; };
  const newer = auto => update(auto, { state: 'available', latest: { version: '1.2.107', releasedAt: '2026-12-25T10:00:00.000Z', changelog: '변경' } });
  const manual = await home('server-auto-home-off', newer(off));
  assert.match(manual.now, /서버 1\.2\.107 업데이트가 있어요/); assert.doesNotMatch(manual.later, /1\.2\.107/);
  const itself = await home('server-auto-home-on', newer(on({ state: 'waiting', version: '1.2.107', inUse: true })));
  assert.doesNotMatch(itself.now, /1\.2\.107/); assert.match(itself.later, /서버 1\.2\.107 업데이트가 있어요서버 자동 업데이트: 켜짐 · 새 버전 1\.2\.107 · 연결이 모두 끝나고 5분 뒤에 업데이트해요\./);
  const stopped = await home('server-auto-home-stopped', newer(on({ state: 'stopped', version: '1.2.107', code: 'update_health_failed' })));
  assert.match(stopped.now, /서버 자동 업데이트멈췄어요: 1\.2\.107 · 새 버전이 제대로 실행되지 않아/); assert.doesNotMatch(stopped.now + stopped.later, /업데이트가 있어요/);
  // A version somebody took the server back from is offered, but nothing has to be done about it.
  const back = await home('server-auto-home-back', newer(on({ state: 'stopped', version: '1.2.107', code: 'went_back' })));
  assert.doesNotMatch(back.now, /1\.2\.107/); assert.match(back.later, /서버 1\.2\.107 업데이트가 있어요서버 자동 업데이트: 멈췄어요: 1\.2\.107 · 서버를 이전 버전으로 되돌려 두었어요\./);
  // An update that did not go through and holds the switch back.
  const person = await home('server-auto-home-person', update(on({ state: 'person' }), { state: 'failed', errorCode: 'update_interrupted', operationId: 'o' }));
  assert.match(person.now, /서버 자동 업데이트켜짐 · 마지막 업데이트가 끝나지 않아 기다려요\. 업데이트 확인을 누르거나/);
  const manualOnly = await home('server-auto-home-unsupported', newer(on({ state: 'unsupported' })));
  assert.match(manualOnly.now, /서버 1\.2\.107 업데이트가 있어요/);
});
