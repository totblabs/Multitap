// backup-reminder-v1: what 홈 says about a server that has no backup file outside itself, and the switch on 백업·복원 that ends it.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin } from './admin-ui-harness.mjs';

const user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const desktops = [{ id: 'pve-101', name: 'Design-01', kind: 'vm', pve_vmid: 101, pve_node: 'node1' }], assigned = [{ username: 'owner', desktop_id: 'pve-101' }];
const ok = value => ({ ok: true, status: 200, json: async () => value });
const ago = days => new Date(Date.now() - days * 86400000 - 60000).toISOString();
// The console over a server that answers with `s.backup` in its facts; `s.put` is what a press of the switch gets.
async function console_(t, name, backup, { assignments = assigned, hash = 'overview' } = {}) {
  const s = { backup, put: body => ok({ enabled: body.enabled }) };
  const status = () => ({ protocol: 'backup-v1', export: { available: true, passphraseMinimum: 12, maxDatabaseBytes: 268435456, last: s.backup?.last ? { at: s.backup.last, size: 1000, actor: 'owner' } : null, ...(s.backup ? { elsewhere: s.backup.elsewhere } : {}) },
    restore: { supported: true, state: 'idle', chunkBytes: 1000, maxFileBytes: 300000000 }, upload: null, last: null, reauthentication: { setupCode: false, mfa: false }, connections: { people: 0, sessions: 0, consoles: 0 } });
  const f = await loadAdmin(t, name, user, { users: [user], desktops, assignments, audit: [], proxmox: { configured: true } }, { deploymentKind: 'docker', respond: (url, options) => {
    if (url.endsWith('/backup/elsewhere') && options.method === 'PUT') return s.put(JSON.parse(options.body));
    if (url.endsWith('/backup')) return ok(status());
    if (url.endsWith('/server-info')) return ok({ service: 'multitap-broker', version: '1.2.107', deployment: { kind: 'docker', configured: true }, update: { state: 'current', feedConfigured: true, applySupported: true }, ...(s.backup ? { backup: s.backup } : {}), checkedAt: '2026-12-25T10:00:00.000Z' });
    return null;
  } });
  f.navigate(hash); await f.settle();
  const text = node => node?.textContent.replace(/\s+/g, ' ') ?? '';
  return Object.assign(s, { f, now: () => text(f.content.querySelector('.todo-panel > .todo-list')), later: () => text(f.content.querySelector('.todo-later')) });
}
const none = /내려받은 서버 백업 파일이 없어요계정, 배정, Host 등록이 이 서버에만 있어요\. 서버가 고장 나면 되살릴 수 없어요\.백업·복원/;

test('home: no file at all is a thing to do now, an old one can wait, a fresh one or another way of backing up says nothing', async t => {
  const never = await console_(t, 'backup-none', { last: null, elsewhere: false });
  assert.match(never.now(), none); assert.doesNotMatch(never.later(), /백업/);
  const link = [...never.f.content.querySelectorAll('.todo-panel a')].find(node => node.textContent === '백업·복원'); assert.match(link.getAttribute('href'), /backup/);
  const old = await console_(t, 'backup-old', { last: ago(41), elsewhere: false });
  assert.doesNotMatch(old.now(), /백업/); assert.match(old.later(), /마지막 서버 백업이 41일 전이에요그 뒤에 바뀐 계정과 배정은 백업에 없어요\./);
  for (const [name, backup] of [['fresh', { last: ago(29), elsewhere: false }], ['elsewhere', { last: null, elsewhere: true }], ['elsewhere-old', { last: ago(200), elsewhere: true }], ['of-an-older-server', null]]) {
    const s = await console_(t, 'backup-' + name, backup); assert.doesNotMatch(s.now() + s.later(), /서버 백업/, name);
  }
});

test('home: a server nobody uses yet has nothing to lose and nothing to say', async t => {
  const s = await console_(t, 'backup-first-steps', { last: null, elsewhere: false }, { assignments: [] });
  assert.doesNotMatch(s.f.content.textContent, /서버 백업 파일이 없어요/);
});

test('the switch on 백업·복원 asks the server once and 홈 says no more; a refusal leaves it as it was; an older server shows none', async t => {
  const s = await console_(t, 'backup-switch', { last: null, elsewhere: false }, { hash: 'backup' });
  const input = () => s.f.content.querySelector('.backup-export input[role=switch]'), writes = () => s.f.writes.filter(value => value.path.endsWith('/backup/elsewhere')).map(value => value.data);
  assert.equal(input().getAttribute('aria-label'), '다른 곳에서 백업해요'); assert.equal(input().hasAttribute('checked'), false); assert.deepEqual(writes(), []);
  s.put = () => ({ ok: false, status: 503, json: async () => ({ error: { code: 'backup_unavailable', message: 'backup_unavailable' } }) });
  s.f.change(input(), true); await s.f.settle(); assert.equal(input().hasAttribute('checked'), false); assert.ok(s.f.window.document.querySelector('#notice .notice-text')?.textContent);
  s.put = body => { s.backup = { last: null, elsewhere: body.enabled }; return ok({ enabled: body.enabled }); };
  s.f.change(input(), true); await s.f.settle(); assert.equal(input().checked, true); assert.deepEqual(writes(), [{ enabled: true }, { enabled: true }]);
  s.f.navigate('overview'); await s.f.settle(); assert.doesNotMatch(s.now() + s.later(), /서버 백업/);
  const old = await console_(t, 'backup-switch-absent', null, { hash: 'backup' }); assert.equal(old.f.content.querySelector('.backup-export input[role=switch]'), null); assert.ok(old.f.content.querySelector('.backup-export'));
});

test('the records and both languages have words for it', async () => {
  const { eventNames } = await import('../admin/js/labels.js');
  assert.equal(eventNames.backup_elsewhere_on, '다른 곳에서 백업한다고 표시'); assert.equal(eventNames.backup_elsewhere_off, '다른 곳에서 백업한다는 표시 지움');
  const ko = (await import('../admin/i18n/ko.js')).default, en = (await import('../admin/i18n/en.js')).default;
  const ids = Object.keys(ko).filter(id => /^overview\.backup|^backup\.elsewhere|backup_elsewhere/.test(id)); assert.equal(ids.length, 8);
  for (const id of ids) { assert.equal(typeof en[id], 'string', id); assert.doesNotMatch(en[id], /[가-힣]/, id); }
  assert.match(en['overview.backupOld'], /\{days\}/);
});
