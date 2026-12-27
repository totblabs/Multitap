// 홈's lines about media over UDP: a server whose saved access policy does not say whether picture and sound go over UDP
// (src/self-access.mjs udpUnanswered) is asked once, and one that sends over it unasked is told of a buffer too small for
// a fast picture (udpSmallBuffer). Both lines lead to the switch.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin } from './admin-ui-harness.mjs';

const user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const desktops = [{ id: 'pve-101', name: 'Design-01', kind: 'vm', pve_vmid: 101, pve_node: 'node1' }], assignments = [{ username: 'owner', desktop_id: 'pve-101' }];
const ok = value => ({ ok: true, status: 200, json: async () => value });
const access = { protocol: 'server-access-v1', revision: 'a'.repeat(64), pending: null, managementOrigin: 'http://192.0.2.10:18480', selfManaged: true, udpPort: 18481,
  applied: { protocol: 'server-access-v1', primaryOrigin: 'http://192.0.2.10:18480', https: { enabled: false, origin: null, mode: 'proxy', listenHost: '0.0.0.0', listenPort: 18443, certFile: null, keyFile: null },
    http: { enabled: true, origin: 'http://192.0.2.10:18480', listenHost: '0.0.0.0', listenPort: 18480 }, trustedProxies: [] },
  fixed: { listenHost: '0.0.0.0', listenPort: 18480, httpsMode: 'proxy', certFile: null, keyFile: null, idlePorts: { https: 18443, http: 18481 }, publishedPort: 18480, publishedHost: '0.0.0.0', serverAddress: '192.0.2.10' },
  udpMedia: { running: true, port: 18481, derivedPort: 18481, media: 'off', sessions: 0, bindings: 0, relays: { host: [], client: [] }, hostRoute: null }, udpSwitch: { saved: null, relay: true, env: null } };
async function home(t, name, facts, udp = {}) {
  const f = await loadAdmin(t, name, user, { users: [user], desktops, assignments, audit: [], proxmox: { configured: true } }, { deploymentKind: 'docker', respond: url => {
    if (url.endsWith('/server-access')) return ok({ ...access, ...udp });
    if (url.endsWith('/server-info')) return ok({ service: 'multitap-broker', version: '1.2.117', deployment: { kind: 'docker', configured: true }, update: { state: 'current', feedConfigured: true, applySupported: true }, ...facts, checkedAt: '2026-12-27T10:00:00.000Z' });
    return null;
  } });
  f.navigate('overview'); await f.settle();
  return Object.assign(f, { now: () => f.content.querySelector('.todo-panel > .todo-list')?.textContent.replace(/\s+/g, ' ') ?? '' });
}

test('홈 asks once where the saved policy does not say, and the line opens 서버 접속 설정 at the switch', async t => {
  const f = await home(t, 'udp-unanswered', { udpUnanswered: true });
  assert.match(f.now(), /화면과 소리를 UDP로 보낼지 정하세요지금은 꺼져 있어요\. 켜면 패킷이 조금 빠져도 화면이 덜 멈춰요\.서버 접속 설정/);
  const link = [...f.content.querySelectorAll('.todo-panel a')].find(node => node.textContent === '서버 접속 설정'), seen = [];
  assert.match(link.getAttribute('href'), /#\/server-access$/);
  f.window.HTMLElement.prototype.scrollIntoView = function () { seen.push(this); };
  link.click(); await f.settle(); await new Promise(resolve => setTimeout(resolve, 20));
  const panel = f.content.querySelector('.server-access-udp');
  assert.ok(panel.querySelector('[data-access-udp-ask]')); assert.equal(seen.includes(panel), true, 'the switch is brought into view');
  // Only that press does: a later look at the page stays where the person is.
  const before = seen.length; f.navigate('overview'); await f.settle(); f.navigate('server-access'); await f.settle(); await new Promise(resolve => setTimeout(resolve, 20));
  assert.equal(seen.slice(before).includes(f.content.querySelector('.server-access-udp')), false);
});

test('홈 says what a small UDP buffer does to the picture, and the line opens the panel that says how to raise it', async t => {
  const f = await home(t, 'udp-small-buffer', { udpSmallBuffer: 425984 }, { udpMedia: { ...access.udpMedia, media: 'on', socket: { recvBuffer: 425984, drops: 0 } }, udpSwitch: { saved: true, relay: true, env: null } });
  assert.match(f.now(), /빠르게 바뀌는 화면이 순간순간 끊길 수 있어요서버가 화면을 받아 두는 공간\(UDP 버퍼\)이 0\.4 MB로 작아요\. 늘리는 방법은 서버 접속 설정에 있어요\.서버 접속 설정/);
  [...f.content.querySelectorAll('.todo-panel a')].find(node => node.textContent === '서버 접속 설정').click(); await f.settle();
  const text = f.content.querySelector('.server-access-udp [data-access-udp-buffer]').textContent;
  assert.match(text, /sudo multitap restart/); assert.match(text, /Proxmox CT는 노드 셸에서, Compose를 직접 운영하면 그 서버에서 이것을 실행하고 서버를 다시 시작하세요: sysctl -w net\.core\.rmem_max=8388608 net\.core\.wmem_max=8388608/);
});

test('홈 says nothing where it is answered, fixed by .env or not this server\'s to ask', async t => {
  const f = await home(t, 'udp-answered', {});
  assert.doesNotMatch(f.now(), /UDP/);
});
