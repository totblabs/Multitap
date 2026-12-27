// 홈's line about the server's disk: said while the next update of a Docker server would not fit (src/update-space.mjs),
// with the room it needs, the room there is and what the app and Host setup files take.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { loadAdmin } from './admin-ui-harness.mjs';

const MB = 1024 * 1024, user = { id: 'owner', username: 'owner', role: 'admin', mustChangeCredentials: false };
const desktops = [{ id: 'pve-101', name: 'Design-01', kind: 'vm', pve_vmid: 101, pve_node: 'node1' }], assignments = [{ username: 'owner', desktop_id: 'pve-101' }];
const ok = value => ({ ok: true, status: 200, json: async () => value });
async function home(t, name, facts) {
  const f = await loadAdmin(t, name, user, { users: [user], desktops, assignments, audit: [], proxmox: { configured: true } }, { deploymentKind: 'docker', respond: url => url.endsWith('/server-info')
    ? ok({ service: 'multitap-broker', version: '1.2.117', deployment: { kind: 'docker', configured: true }, update: { state: 'available', latest: { version: '1.2.118' }, feedConfigured: true, applySupported: true }, ...facts, checkedAt: '2026-12-27T10:00:00.000Z' }) : null });
  f.navigate('overview'); await f.settle();
  return f.content.querySelector('.todo-panel').textContent.replace(/\s+/g, ' ');
}

test('홈 names the room an update needs, the room there is and what the setup files take, before it offers the update', async t => {
  assert.match(await home(t, 'update-space', { updateSpace: { freeBytes: 700 * MB, neededBytes: 1331 * MB, installerBytes: 2048 * MB } }),
    /서버의 디스크 공간이 모자라 다음 업데이트를 못 할 수 있어요업데이트에 1\.3 GB쯤 필요한데 700 MB 남았어요\. 앱·Host 설치 파일이 2\.0 GB를 써요\. 서버의 디스크를 늘리거나, 서버에 모아 둔 백업을 지워 주세요\..*서버 1\.2\.118 업데이트가 있어요/);
});

test('홈 says nothing of the disk where the next update fits', async t => {
  assert.doesNotMatch(await home(t, 'update-space-enough', {}), /디스크/);
});
