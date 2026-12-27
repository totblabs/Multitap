// 데스크톱 › 로컬 PC › 원격 켜기 (wake-relay-v1): the words say whether the wake signal can leave now and how.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin, workspaceFixture } from './admin-ui-harness.mjs';

const mac = 'D8:BB:C1:12:34:56';
const pc = (id, name, route, adapter = {}) => ({ id, kind: 'pc', localPcApproved: true, name, host: { connected: false },
  wake: { adapters: [{ mac, wakeEnabled: true, magicPacket: true, ...adapter }], reportedAt: '2026-11-02T00:00:00.000Z', ...(route ? { route } : {}) } });

test('원격 켜기 tells how the wake signal leaves: the server, Hosts on the PC\'s network, or not now and why', async t => {
  const { user, inventory } = workspaceFixture();
  const cases = [
    ['pc-older', '이전 답', undefined, '가능 · ' + mac, /서버와 같은 네트워크\(브로드캐스트 범위\)에 있어야 켜져요\./],
    ['pc-server', '서버가 보냄', { server: true, relays: 0, network: 'known' }, '가능 · ' + mac, /서버와 같은 네트워크\(브로드캐스트 범위\)에 있어야 켜져요\./],
    ['pc-both', '둘 다', { server: true, relays: 1, network: 'known' }, '가능 · ' + mac, /서버와, 같은 네트워크에 연결된 Host 1대가 켜기 신호를 보내요\./],
    ['pc-hosts', 'Host가 보냄', { server: false, relays: 2, network: 'known' }, '가능 · ' + mac, /같은 네트워크에 연결된 Host 2대가 서버 대신 켜기 신호를 보내요\./],
    ['pc-norelay', 'Host 없음', { server: false, relays: 0, network: 'known' }, '지금 불가 (같은 네트워크에 연결된 Host 없음) · ' + mac, /Docker로 설치한 서버는 켜기 신호를 직접 보낼 수 없어요\. PC와 같은 네트워크의 다른 Host\(1\.1\.99 이상\)가 연결되어 있으면 그 Host가 대신 보내요\./],
    ['pc-untold', '이전 Host', { server: false, relays: 0, network: 'untold' }, '지금 불가 (PC의 Host 업데이트 필요) · ' + mac, /PC의 Host를 1\.1\.99 이상으로 업데이트하면 같은 네트워크의 다른 Host가 대신 보내요\./],
    ['pc-none', '네트워크 모름', { server: false, relays: 0, network: 'none' }, '지금 불가 (PC의 네트워크를 아직 모름) · ' + mac, /PC의 Host가 유선 랜의 네트워크를 아직 알리지 못했어요\. PC가 유선 랜으로 공유기\(게이트웨이\)가 있는 네트워크에 연결된 채 켜져 있으면 Host가 스스로 알려요\./],
  ];
  for (const [id, name, route] of cases) inventory.desktops.push(pc(id, name, route));
  // Windows' own setting is off: that is what the words say, whatever the route.
  inventory.desktops.push(pc('pc-off', '설정 꺼짐', { server: false, relays: 0, network: 'known' }, { wakeEnabled: false }));
  inventory.fixtureHosts.push(...[...cases.map(([id]) => id), 'pc-off'].map((id, index) => ({ desktopId: id, hostId: `00000000-0000-4000-8000-0000000001${String(index).padStart(2, '0')}`, version: '1.1.99' })));
  const f = await loadAdmin(t, 'wake-route', user, inventory);
  f.navigate('desktops'); await f.settle();
  for (const [id, , , words, title] of cases) {
    f.pickVm(id); await f.settle();
    const wake = f.content.querySelector('.dt-main .wake-fact');
    assert.equal(wake.textContent, words, id);
    assert.match(wake.title, title, id);
    assert.match(wake.title, new RegExp(mac + ' · Windows 깨우기 켜짐 · 매직 패킷 켜짐'), id);
  }
  f.pickVm('pc-off'); await f.settle();
  assert.equal(f.content.querySelector('.dt-main .wake-fact').textContent, 'Windows 설정 꺼짐 · ' + mac);
});

// 데스크톱 › 로컬 PC › 절전하지 않기 (host-awake-v1): what the PC's Host holds now, or that nothing is known.
test('절전하지 않기 says 켜짐 or 꺼짐 for a PC that is on, and 알 수 없음 otherwise', async t => {
  const { user, inventory } = workspaceFixture();
  const cases = [['pc-awake-on', '켜 둠', true, '켜짐', /스스로 절전하지 않도록 요청/], ['pc-awake-off', '꺼 둠', false, '꺼짐', /Windows 설정대로 절전/], ['pc-awake-none', '꺼진 PC', null, '알 수 없음', /Host가 1\.1\.101 이상/], ['pc-awake-older', '이전 답', undefined, '알 수 없음', /Host가 1\.1\.101 이상/]];
  for (const [id, name, awake] of cases) inventory.desktops.push({ ...pc(id, name, { server: true, relays: 0, network: 'known' }), ...(awake === undefined ? {} : { awake }) });
  inventory.fixtureHosts.push(...cases.map(([id], index) => ({ desktopId: id, hostId: `00000000-0000-4000-8000-0000000002${String(index).padStart(2, '0')}`, version: '1.1.101' })));
  const f = await loadAdmin(t, 'awake', user, inventory);
  f.navigate('desktops'); await f.settle();
  for (const [id, , , words, title] of cases) {
    f.pickVm(id); await f.settle();
    const fact = f.content.querySelector('.dt-main .awake-fact');
    assert.equal(fact.textContent, words, id);
    assert.match(fact.title, title, id);
    assert.ok([...f.content.querySelectorAll('.dt-main th, .dt-main dt, .dt-main td, .dt-main span')].some(node => node.textContent === '절전하지 않기'), id + ': the row is named');
  }
});

// The same row changes it (PUT /desktops/:id/awake): one button beside the word while the PC's Host holds a
// choice, none while nothing is known. What the row says afterwards is what the server's list says.
test('절전하지 않기 is turned on and off from its row, says what happened, and offers nothing while it is unknown', async t => {
  const { user, inventory } = workspaceFixture();
  inventory.desktops.push({ ...pc('pc-turn', '바꿀 PC', { server: true, relays: 0, network: 'known' }), awake: false }, { ...pc('pc-unknown', '꺼진 PC', { server: true, relays: 0, network: 'known' }), awake: null });
  inventory.fixtureHosts.push({ desktopId: 'pc-turn', hostId: '00000000-0000-4000-8000-000000000301', version: '1.1.101' }, { desktopId: 'pc-unknown', hostId: '00000000-0000-4000-8000-000000000302', version: '1.1.101' });
  let refuse = null, held = null;
  const f = await loadAdmin(t, 'awake-turn', user, inventory, { respond: async (url, options) => {
    if (!url.endsWith('/desktops/pc-turn/awake')) return null;
    assert.equal(options.method, 'PUT');
    if (held) await held;
    if (refuse) return { ok: false, status: refuse.status, json: async () => ({ error: { code: refuse.code } }) };
    const enabled = JSON.parse(options.body).enabled;
    inventory.desktops.find(d => d.id === 'pc-turn').awake = enabled;
    return { ok: true, status: 200, json: async () => ({ ok: true, awake: enabled }) };
  } });
  const row = () => f.content.querySelector('.dt-main .awake-row'), word = () => f.content.querySelector('.dt-main .awake-fact').textContent, turn = () => f.content.querySelector('.dt-main [data-awake-turn]');
  const said = () => { const node = document.querySelector('#notice'); return node.hidden ? null : { text: node.querySelector('.notice-text').textContent, error: node.className === 'is-error' }; };
  const press = async () => { turn().dispatchEvent(new f.window.Event('click')); await f.settle(); };
  f.navigate('desktops'); await f.settle();
  f.pickVm('pc-unknown'); await f.settle();
  assert.equal(word(), '알 수 없음'); assert.equal(turn(), null, 'nothing to press while nothing is known');
  f.pickVm('pc-turn'); await f.settle();
  assert.ok(row()); assert.equal(word(), '꺼짐');
  assert.equal(turn().textContent, '켜기'); assert.equal(turn().getAttribute('aria-label'), '절전하지 않기 켜기'); assert.equal(turn().getAttribute('data-awake-turn'), 'on');
  await press();
  assert.deepEqual(f.writes.filter(w => w.path.endsWith('/awake')), [{ path: '/api/v1/admin/desktops/pc-turn/awake', data: { enabled: true } }]);
  assert.equal(word(), '켜짐'); assert.equal(turn().textContent, '끄기'); assert.equal(turn().getAttribute('aria-label'), '절전하지 않기 끄기');
  assert.deepEqual(said(), { text: '바꿀 PC: 절전하지 않기를 켰어요.', error: false });
  await press();
  assert.equal(word(), '꺼짐'); assert.deepEqual(said(), { text: '바꿀 PC: 절전하지 않기를 껐어요.', error: false });
  assert.deepEqual(f.writes.filter(w => w.path.endsWith('/awake')).map(w => w.data.enabled), [true, false]);
  // A refusal: its words, and the row keeps what the PC holds.
  for (const [code, status, words] of [['pc_awake_no_answer', 504, 'PC의 Host가 답하지 않았어요. 잠시 뒤 다시 해 보세요.'], ['pc_awake_refused', 409, 'PC가 바꾸지 못했어요. 까닭은 기록에 남았어요.'], ['pc_awake_unavailable', 409, 'PC가 켜져 있고 Host가 1.1.101 이상일 때 바꿀 수 있어요.']]) {
    refuse = { code, status };
    await press();
    assert.deepEqual(said(), { text: words, error: true }, code);
    assert.equal(word(), '꺼짐', code); assert.equal(turn().disabled, false, code);
  }
  refuse = null;
  // While one request is under way the button says so and a second press asks nothing.
  let release; held = new Promise(resolve => { release = resolve; });
  const before = f.writes.filter(w => w.path.endsWith('/awake')).length;
  turn().dispatchEvent(new f.window.Event('click')); await f.settle();
  assert.equal(turn().disabled, true); assert.equal(turn().textContent, '바꾸는 중…');
  turn().dispatchEvent(new f.window.Event('click')); await f.settle();
  assert.equal(f.writes.filter(w => w.path.endsWith('/awake')).length, before + 1, 'one request at a time');
  release(); held = null; await f.settle();
  assert.equal(word(), '켜짐'); assert.equal(turn().disabled, false);
});

// A 종료 or 다시 시작 this PC's Windows took and did not carry out (server/src/pc-power.mjs): the row says so beside the
// name, and the window says what to look at. The PC answers, so it stays 접속 가능.
test('a PC that did not carry out a 종료 or 다시 시작 says so in its row and in its window', async t => {
  const { user, inventory } = workspaceFixture();
  const cases = [['pc-restart', '재시작 PC', 'reboot', '다시 시작되지 않았어요'], ['pc-shutdown', '종료 PC', 'shutdown', '종료되지 않았어요'], ['pc-fine', '멀쩡한 PC', undefined, null], ['pc-newer', '모르는 말', 'hibernate', null]];
  for (const [id, name] of cases) inventory.desktops.push({ ...pc(id, name, { server: true, relays: 0, network: 'known' }), host: { connected: true, version: '1.1.108' } });
  inventory.fixtureHosts.push(...cases.map(([id, , stillOn], index) => ({ desktopId: id, hostId: `00000000-0000-4000-8000-0000000004${String(index).padStart(2, '0')}`, version: '1.1.108', connected: true, ...(stillOn ? { stillOn } : {}) })));
  const f = await loadAdmin(t, 'still-on', user, inventory);
  f.navigate('desktops'); await f.settle();
  for (const [id, , , words] of cases) {
    const item = () => f.content.querySelector(`[data-focus=vm-pick-${id}]`);
    assert.equal(item().getAttribute('data-status'), 'ok', id);
    assert.equal(item().closest('td').querySelector('.vm-list-why')?.textContent ?? null, words, id);
    f.pickVm(id); await f.settle();
    const alert = f.content.querySelector('.dt-alert[data-problem=still-on]');
    assert.equal(alert?.textContent ?? null, words && words + 'Windows가 요청을 받았지만 PC가 아직 켜져 있어요. 저장할지 묻는 프로그램이 있을 수 있으니 본체 화면을 확인하세요. 화면이 어둡거나 멈춰서 반응이 없으면 전원 버튼을 길게 눌러 끄세요.', id);
  }
  const en = (await import('../admin/i18n/en.js')).default;
  assert.deepEqual([en['hosts.notRestarted'], en['hosts.notShutDown']], ["Didn't restart", "Didn't shut down"]);
});
