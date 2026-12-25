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
