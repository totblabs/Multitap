import test from 'node:test';
import assert from 'node:assert/strict';
import { auditEntry, hostEntries } from '../admin/js/timeline.js';
import { date } from '../admin/js/dom.js';
import { safeHostEvent } from '../src/host-diagnostics.mjs';

test('Encoder usage history names actual vendors without promoting initialization or CPU fallback to GPU', () => {
  const values = [
    { stage: 3, format: 0x10de, owned: true }, { stage: 4, format: 0x1002, owned: true },
    { stage: 5, format: 0x8086, owned: true }, { stage: 1, format: 0, owned: false, fallback: 43 },
    { stage: 2, format: 0, owned: false }, { stage: 3, format: 0x10de, owned: false },
    { stage: 3, format: 0x1002, owned: true }, { stage: 3, format: 0x10de, owned: true, active: false },
    { stage: '3', format: 0x10de, owned: true }, { stage: 3, format: 0x10de, owned: true, fallback: 31 },
  ];
  const entries = hostEntries([{ desktopId: 'fixture-pc', diagnostics: { version: 'fixture', events: values.map(v => ({
    time: '2026-10-30T01:02:03.004Z', event: 'hostAction', values: { action: 254, ok: true, active: true, fallback: 0, error: 0, items: 0, ...v },
  })) } }]);
  assert.deepEqual(entries.slice(0, 5).map(v => v.title), ['인코더 사용 · NVIDIA NVENC', '인코더 사용 · AMD AMF', '인코더 사용 · Intel QSV', '인코더 사용 · CPU x264', '인코더 사용 · CPU Windows MFT']);
  assert.ok(entries[3].detail.includes('GPU 장치 연결이 끊김'));
  assert.ok(entries[3].detail.includes('당시 CPU H.264 출력 확인'));
  assert.equal(entries[3].failure, false, 'successful CPU fallback is not a failed frame or GPU success');
  for (const entry of entries.slice(5)) {
    assert.match(entry.title, /출력 미확인/);
    assert.ok(!entry.title.startsWith('인코더 사용'));
    assert.ok(!entry.detail.includes('당시 GPU H.264 출력 확인'));
  }
  assert.ok(entries.every(v => v.detail.includes('현재 연결 상태를 뜻하지 않아요.')));
  assert.equal(entries[0].time, Date.parse('2026-10-30T01:02:03.004Z'));
});

test('Host action codes are named and the display restore detail is readable', () => {
  const [named, unknown] = hostEntries([{ desktopId: 'pve-149', diagnostics: { version: '0.2.63', events: [
    { time: '2026-10-26T00:40:02.309Z', event: 'hostAction', values: { action: 214, ok: false, stage: 7, missing: 1, consoleExpected: true } },
    { time: '2026-10-26T00:41:02.309Z', event: 'hostAction', values: { action: 999, ok: true } },
  ] } }]);
  assert.equal(named.title, 'Host 작업 · 화면 구성 복원');
  assert.deepEqual(named.detail, ['성공 아니요', '단계 7', '미복원 1', '콘솔 복원 필요 예']);
  assert.equal(named.failure, true);
  // An unknown code keeps the generic title and its number.
  assert.equal(unknown.title, 'Host 작업');
  assert.ok(unknown.detail.includes('작업 999'));
});

test('A remote Host update record names its state and reason', () => {
  const [rejected] = hostEntries([{ desktopId: 'pve-149', diagnostics: { version: '0.2.62', events: [
    { time: '2026-10-26T01:14:14.000Z', event: 'hostAction', values: { action: 230, error: 4, ok: false, stage: 8 } },
  ] } }]);
  assert.equal(rejected.title, 'Host 작업 · 원격 Host 업데이트');
  assert.deepEqual(rejected.detail, ['거절', '이미 같은 버전이에요.']);
});

test('Print records are told apart from media drops, also as the 240 that Hosts 0.2.73-0.2.76 sent', () => {
  const [legacy, current, dropped] = hostEntries([{ desktopId: 'pve-170', diagnostics: { version: '0.2.76', events: [
    { time: '2026-10-26T21:20:52.826Z', event: 'hostAction', values: { action: 240, error: 0, expected: 0, ok: false, stage: 30 } },
    { time: '2026-10-26T21:21:52.826Z', event: 'hostAction', values: { action: 242, error: 0, expected: 0, ok: true, stage: 21 } },
    { time: '2026-10-26T21:22:52.826Z', event: 'hostAction', values: { action: 240, stage: 1, dropped: 12 } },
  ] } }]);
  assert.equal(legacy.title, 'Host 작업 · 인쇄');
  assert.equal(legacy.detail[0], '기본 프린터 지정 실패');
  assert.equal(legacy.failure, true);
  assert.equal(current.title, 'Host 작업 · 인쇄');
  assert.equal(current.detail[0], 'PC에서 인쇄함');
  assert.equal(dropped.title, 'Host 작업 · 전송 지연 · 프레임 건너뜀');
});

test('A failed default printer names its reason and Windows error; drive records name stage, reason and cause', () => {
  const [refused, unlisted, mapped, failed] = hostEntries([{ desktopId: 'pve-170', diagnostics: { version: '0.2.80', events: [
    { time: '2026-10-27T01:00:00.000Z', event: 'hostAction', values: { action: 242, error: 5, expected: 0, ok: false, stage: 30, cause: 1801 } },
    { time: '2026-10-27T01:00:01.000Z', event: 'hostAction', values: { action: 242, error: 99, expected: 0, ok: false, stage: 30 } },
    { time: '2026-10-27T01:00:02.000Z', event: 'hostAction', values: { action: 247, stage: 2, ok: true, expected: 1, missing: 0, error: 0 } },
    { time: '2026-10-27T01:00:03.000Z', event: 'hostAction', values: { action: 247, stage: 3, ok: false, expected: 2, missing: 1, error: 3, cause: 1222 } },
  ] } }]);
  assert.deepEqual(refused.detail.slice(0, 2), ['기본 프린터 지정 실패', 'Windows가 기본 프린터 지정을 거부함']);
  assert.equal(refused.detail.at(-1), 'Windows 오류 1801');
  assert.equal(unlisted.detail[0], '기본 프린터 지정 실패');
  assert.ok(unlisted.detail[1], 'an unknown reason still shows its number');
  assert.equal(mapped.title, 'Host 작업 · 공유 폴더');
  assert.equal(mapped.detail[0], '드라이브 연결됨');
  assert.equal(failed.detail[0], '드라이브 연결 실패');
  assert.ok(failed.detail.includes('드라이브 연결 실패'), 'the reason code 3 is named');
  assert.equal(failed.detail.at(-1), 'Windows 오류 1222');
  assert.equal(failed.failure, true);
});

test('Host display adapter cleanup and USB controller records are named with their counts', () => {
  const [inventory, cleanup, adopted, replaced, unavailable] = hostEntries([{ desktopId: 'pve-170', diagnostics: { version: '0.2.139', events: [
    { time: '2026-11-02T01:00:00.000Z', event: 'hostAction', values: { action: 273, stage: 0, expected: 1, stale: 2, missingOwned: 0, fallback: 1, items: 1, ok: false } },
    { time: '2026-11-02T01:00:01.000Z', event: 'hostAction', values: { action: 273, stage: 1, items: 2, missing: 1, error: 0 } },
    { time: '2026-11-02T01:00:02.000Z', event: 'hostAction', values: { action: 250, stage: 29 } },
    { time: '2026-11-02T01:00:03.000Z', event: 'hostAction', values: { action: 250, stage: 30, expected: 2 } },
    { time: '2026-11-02T01:00:04.000Z', event: 'hostAction', values: { action: 250, stage: 8, expected: 5 } },
  ] } }]);
  assert.equal(inventory.title, 'Host 작업 · 가상 화면 장치 정리');
  assert.deepEqual(inventory.detail, ['가상 화면 장치 목록 바뀜', '사용 중 1', '이전 버전 2', '중복 0', '확인 안 됨 1', '다른 제품 1']);
  assert.deepEqual(cleanup.detail, ['자동 정리', '제거 2', '다시 시작 대기 1', '실패 0']);
  assert.equal(adopted.detail[0], 'Multitap USB 컨트롤러를 넘겨받음');
  assert.deepEqual(replaced.detail.slice(0, 2), ['Host 설정에서 USB 컨트롤러 교체', '제거 2개']);
  assert.deepEqual(unavailable.detail.slice(0, 2), ['USB 컨트롤러 사용 불가', '컨트롤러: 다른 프로그램 것']);
});

test('WinFsp drive stages are named; a failed WinFsp mount shows the NTSTATUS behind the fallback to WebDAV', () => {
  const [mounted, fallback, unusable, helper] = hostEntries([{ desktopId: 'pve-170', diagnostics: { version: '0.2.80', events: [
    { time: '2026-10-27T02:00:00.000Z', event: 'hostAction', values: { action: 247, stage: 13, ok: true, expected: 2, missing: 0, error: 0 } },
    { time: '2026-10-27T02:00:01.000Z', event: 'hostAction', values: { action: 247, stage: 14, ok: false, expected: 1, missing: 1, error: 3, cause: 3221225506 } },
    { time: '2026-10-27T02:00:02.000Z', event: 'hostAction', values: { action: 247, stage: 15, ok: false, expected: 1, missing: 1 } },
    { time: '2026-10-27T02:00:03.000Z', event: 'hostAction', values: { action: 247, stage: 16, ok: false, error: 12 } },
  ] } }]);
  assert.equal(mounted.detail[0], 'WinFsp 드라이브 연결');
  assert.equal(fallback.detail[0], 'WinFsp 연결 실패 · 기본 방식(WebDAV)으로 전환');
  assert.equal(fallback.detail.at(-1), 'Windows 오류 3221225506');
  assert.equal(fallback.failure, true);
  assert.equal(unusable.detail[0], 'WinFsp 사용 불가 · 기본 방식(WebDAV)으로 연결');
  assert.equal(helper.detail[0], 'WinFsp 도우미 종료 · 공유 폴더 끝남');
  assert.ok(helper.detail.includes('드라이브 도우미 실패'));
});

test('two-step sign-in failures and blocks read as failures with their count, minutes or the daily cap', async () => {
  const { auditEntry } = await import('../admin/js/timeline.js');
  const id = '11111111-2222-4333-8444-555555555555', users = new Map([[id, { id, username: 'alice' }]]), desktops = new Map();
  const entry = (event, subject) => auditEntry({ id: 1, created_at: 0, event, actor: id, subject }, users, desktops);
  const failed = entry('mfa_failed', id + ':5');
  assert.deepEqual([failed.title, failed.account, failed.failure, failed.detail], ['2단계 인증 실패', 'alice', true, ['실패 5회']]);
  assert.deepEqual(entry('mfa_locked', id + ':4').detail, ['4분 동안 막힘']); assert.equal(entry('mfa_locked', id + ':4').title, '2단계 인증 막힘');
  assert.deepEqual(entry('mfa_locked', id + ':day').detail, ['오늘은 복구 코드로만 로그인']);
  assert.deepEqual(entry('mfa_locked', id + ':<b>').detail, [], 'anything else adds nothing');
});

test('A check of the registered VMs says what it found; the rows older servers wrote at every visit are bookkeeping', () => {
  const entry = subject => auditEntry({ id: 1, created_at: 0, event: 'registered_hosts_refreshed', actor: 'owner', subject }, new Map(), new Map());
  const read = value => [value.routine, value.failure, value.detail];
  assert.deepEqual(read(entry('3:0')), [false, false, ['VM 3대 확인']]);
  assert.deepEqual(read(entry('3:1')), [false, true, ['VM 3대 중 1대를 확인하지 못함']]);
  const refused = entry('3:0:proxmox_unreachable');
  assert.deepEqual([refused.routine, refused.failure, refused.code, refused.codeLabel], [false, true, 'proxmox_unreachable', 'Proxmox 서버에 연결하지 못했어요. 켜져 있는지, 주소가 맞는지 확인하세요.']);
  assert.deepEqual(read(entry('3')), [true, false, []]);
});

test('An unexpected stop of Windows says why, how long it ran and with which graphics card', () => {
  const desktops = new Map([['pve-184', { id: 'pve-184' }]]), entry = subject => auditEntry({ id: 1, created_at: '2026-12-19T00:00:00.000Z', event: 'windows_stopped', actor: 'host-1', subject }, new Map(), desktops);
  const known = entry('pve-184:900:bugcheck:0x50:4318:7032:153941');
  assert.equal(known.title, 'Windows가 정상 종료 없이 꺼짐'); assert.equal(known.actor, 'Host'); assert.equal(known.desktopId, 'pve-184'); assert.equal(known.failure, true); assert.equal(known.code, '0x50');
  assert.deepEqual(known.detail, ['블루 스크린 0x50', 'Host가 실행된 지 15분 뒤', '그래픽카드 NVIDIA 539.41']);
  assert.equal(known.codeLabel, '블루 스크린 0x50', 'the cause in the record window, not "unknown"'); assert.equal(entry('pve-184:5:silent::::').codeLabel, 'Windows가 멈췄거나 전원이 끊김');
  assert.deepEqual(entry('pve-184:46520:silent::::').detail, ['Windows가 멈췄거나 전원이 끊김', 'Host가 실행된 지 12시간 뒤']);
  assert.deepEqual(entry('pve-184::unknown::::').detail, ['Windows가 멈췄거나, 블루 스크린이거나, 전원이 끊김']);
  assert.deepEqual(entry('pve-184:60:silent::4098:1:153941').detail.at(-1), '그래픽카드 AMD', 'the short driver number is NVIDIA\'s own');
  const [row] = hostEntries([{ desktopId: 'pve-184', diagnostics: { version: '1.1.86', events: [{ time: '2026-12-19T00:00:00.000Z', event: 'hostAction', values: { action: 286, stage: 1, cause: 1, win32: 0x50, runSeconds: 900, graphicsVendor: 4318, graphicsDriver: 153941, ok: false } }] } }]);
  assert.match(row.title, /Windows가 정상 종료 없이 꺼짐/); assert.deepEqual(row.detail, known.detail);
});

test('A report Windows wrote about itself says what it noted, what that usually has to do with, and when', () => {
  const shown = values => hostEntries([{ desktopId: 'pve-184', diagnostics: { version: '1.1.108', events: [{ time: '2026-12-27T02:00:00.000Z', event: 'hostAction', values: { action: 303, stage: 1, ok: false, reportUtc: 1798335067, ...values } }] } }])[0];
  const made = date(1798335067000), detail = values => shown(values).detail;
  const engine = shown({ cause: 1, win32: 0x141, reportAgeSeconds: 1733, started: false });
  assert.match(engine.title, /Windows가 문제를 기록함/); assert.equal(engine.failure, true); assert.equal(engine.desktopId, 'pve-184');
  assert.deepEqual(engine.detail, ['그래픽 엔진이 제때 대답하지 않아 Windows가 초기화함 (0x141)', '대개 그래픽 드라이버와 관련 있음', `${made}에 기록, 그 뒤로 Windows를 다시 시작하지 않음`]);
  assert.deepEqual(detail({ cause: 2, win32: 0x1cc, reportAgeSeconds: 1733, started: true }), ['Windows 커널이 잠금 하나를 너무 오래 기다림 (0x1CC)', '대개 드라이버와 관련 있음', `${made}에 기록, 그 뒤에 Windows가 다시 켜짐`]);
  // A Host's first look tells reports of up to 30 days ago: they stand in the log, and are no failure of today.
  assert.deepEqual([3600, 86400, 86401, 20 * 86400, undefined].map(reportAgeSeconds => shown({ cause: 1, win32: 0x141, ...(reportAgeSeconds === undefined ? {} : { reportAgeSeconds, started: true }) }).failure), [true, true, false, false, true]);
  // The Host leaves both out when the report lies ahead of the desktop's clock.
  assert.deepEqual(detail({ cause: 1, win32: 0x117 }), ['그래픽 드라이버가 제때 대답하지 않아 Windows가 초기화함 (0x117)', `${made}에 기록, 그 뒤에 데스크톱의 시계가 바뀜`]);
  // A code without words is shown as it is, with Windows' own name of the kind, and nothing is said about it.
  assert.deepEqual(detail({ cause: 1, win32: 0x1b0, reportAgeSeconds: 5, started: false }).slice(0, -1), ['Windows가 남긴 코드 0x1B0 (WATCHDOG)']);
  assert.deepEqual(detail({ cause: 0, win32: 0x1b0, reportAgeSeconds: 5, started: false }).slice(0, -1), ['Windows가 남긴 코드 0x1B0']);
  assert.deepEqual(detail({ cause: 99, win32: 0x1b0, reportAgeSeconds: 5, started: false }).slice(0, -1), ['Windows가 남긴 코드 0x1B0'], 'a kind of a newer Host');
});

test('a crash of a Host program says in which file and how it got there, for today and for a crash before the update', () => {
  const shown = values => hostEntries([{ desktopId: 'pc-1', diagnostics: { version: '1.1.124', events: [{ time: '2027-01-02T02:00:00.000Z', event: 'hostAction', values: { action: 314, ok: false, ...values } }] } }])[0], detail = values => shown(values).detail;
  const made = date(1798796952000), one = { stage: 1, format: 1, cause: 2, moduleOffset: 0x53f1b, moduleBuild: 2610010248, win32: 0xc0000005, hostVersion: 1001123, runSeconds: 5460, reportUtc: 1798796952, reportAgeSeconds: 600 };
  const entry = shown(one); assert.equal(entry.title, 'Host 작업 · Host 프로그램이 오류로 끝난 곳'); assert.equal(entry.failure, true); assert.equal(entry.desktopId, 'pc-1');
  assert.deepEqual(entry.detail, ['MultitapHost.exe 1.1.123', '끝난 곳 ntdll.dll+0x53F1B (0xC0000005)', '그 파일의 빌드 26100.10248', '실행된 지 5,460초 뒤', `${made}에 기록`]);
  assert.deepEqual([600, 86400, 86401, undefined].map(reportAgeSeconds => shown({ ...one, reportAgeSeconds }).failure), [true, true, false, true]);
  // Crash after crash in one place: the Host tells three of an hour, and how many it did not.
  assert.deepEqual(detail({ ...one, dropped: 37 }), [...entry.detail, '그 전에 같은 곳에서 끝난 37번은 적지 않음']);
  // What the Host does not know is left out, and so is what this server does not know of a newer Host.
  assert.deepEqual(detail({ stage: 1, format: 2, cause: 0, win32: 0xc0000409 }), ['MultitapHostSettings.exe', '끝난 곳 파일이 아닌 곳 (0xC0000409)']);
  assert.deepEqual(detail({ stage: 1, format: 1, cause: 999, moduleOffset: 16, missing: 1, win32: 0xc0000005, hostVersion: 2000010 }), ['MultitapHost.exe 2.0.10', '끝난 곳 목록에 없는 파일+0x10 (0xC0000005)', '그 파일은 이미 메모리에서 내려가 있었음']);
  assert.match(detail({ stage: 1, format: 99, cause: 1, moduleOffset: 16, win32: 0xc0000005 })[0], /99/);
  // The way: four places in a row, the crash itself first; how it ends stands in the last row, what was left out in the first.
  const way = { stage: 2, win32: 0xc0000409, items: 6, dropped: 9 };
  assert.deepEqual(detail({ ...way, cause: 1, frame: 0, module1: 1, offset1: 0x1234, module2: 2, offset2: 0x10, module3: 0, offset3: 0, module4: 100, offset4: 0x20 }), ['끝난 곳에서 거슬러 간 1~4번째, 모두 6곳 (0xC0000409)', 'MultitapHost.exe+0x1234 ← ntdll.dll+0x10 ← 파일이 아닌 곳 ← amd*+0x20', '오류를 나르기만 한 9곳은 뺌']);
  assert.deepEqual(detail({ ...way, cause: 1, frame: 4, module1: 1, offset1: 1, module2: 4, offset2: 2 }), ['끝난 곳에서 거슬러 간 5~6번째, 모두 6곳 (0xC0000409)', 'MultitapHost.exe+0x1 ← kernel32.dll+0x2', '그 앞에 더 있음']);
  assert.deepEqual(detail({ stage: 2, win32: 0xc0000005, items: 1, cause: 2, frame: 0, module1: 1, offset1: 1 }).at(-1), '그 앞은 깨져 있어 읽지 못함');
  assert.equal(detail({ stage: 2, win32: 0xc0000005, items: 1, cause: 0, frame: 0, module1: 1, offset1: 1 }).length, 2); assert.equal(shown({ stage: 2, win32: 0xc0000005, items: 1, cause: 0, frame: 0, module1: 1, offset1: 1 }).failure, true);
  assert.ok(detail({ stage: 7, win32: 5 }).length > 0, 'a stage of a newer Host keeps its numbers');
});

test('the lock screen of a PC opened from the app is told in words, and only what went wrong is a problem', () => {
  const shown = values => hostEntries([{ desktopId: 'pc-1', diagnostics: { version: '1.1.121', events: [{ time: '2027-01-01T02:00:00.000Z', event: 'hostAction', values: { action: 310, ...values } }] } }])[0], of = values => [shown(values).detail, shown(values).failure];
  assert.match(shown({ stage: 1, ok: true, readyMs: 168 }).title, /앱에서 잠금 화면 열기/);
  assert.deepEqual(of({ stage: 1, ok: true, readyMs: 168 }), [['0.2초 만에 열림'], false]);
  assert.deepEqual([1, 2, 3, 4].map(error => of({ stage: 2, error, ok: false })), [[['Windows가 잠겨 있지 않았음'], false], [['잠금 화면을 가져오지 못함'], true], [['서버에 연결하지 못함'], true], [['먼저 Ctrl+Alt+Del을 눌러야 하는 Windows'], false]]);
  assert.deepEqual(of({ stage: 3, error: 1, cause: 1, kib: 3000, runSeconds: 5, ok: true }), [['잠금이 풀림, 5초 동안 열려 있었음', '덮고 있던 시계 화면을 치움'], false]);
  assert.deepEqual([0, 2, 4, 3, 2460].map(error => of({ stage: 3, error, cause: 0, runSeconds: 1, ok: false })), [[['잠금을 풀지 않고 닫음, 1초 동안 열려 있었음'], false], [['로그아웃됐거나 다른 곳에서 Windows를 씀'], false], [['잠금 화면이 보이지 않음'], true], [['오류로 끝남 (3)'], true], [['오류로 끝남 (2460)'], true]]);
});

test('what 자동으로 잠그지 않기 did and how Windows was locked are told in words, and only a refusal is a problem', () => {
  const shown = values => hostEntries([{ desktopId: 'pc-1', diagnostics: { version: '1.1.122', events: [{ time: '2027-01-01T02:00:00.000Z', event: 'hostAction', values: { action: 312, ...values } }] } }])[0], of = values => [shown(values).detail, shown(values).failure];
  assert.match(shown({ stage: 1, ok: true, items: 3 }).title, /자동으로 잠그지 않기/);
  assert.deepEqual(of({ stage: 1, format: 2, items: 3, expected: 15, missing: 0, cause: 0, win32: 0, changed: false, active: true, ok: true }), [['켜짐, Windows 설정 3개를 바꿈'], false]);
  assert.deepEqual(of({ stage: 1, format: 5, items: 2, expected: 15, missing: 0, cause: 4, win32: 0, changed: true, active: true, ok: true }), [['켜짐, Windows 설정 2개를 바꿈', '다른 곳에서 바뀌어 다시 맞춤', '그래도 잠그는 정책: 입력이 없는 시간 제한'], false]);
  assert.deepEqual(of({ stage: 1, format: 1, items: 0, expected: 3, missing: 0, cause: 0, win32: 0, changed: false, active: false, ok: true }), [['켜짐, 바꿀 것이 없었음', '로그인한 사람이 없어 로그인하면 마저 적용됨'], false]);
  const refused = of({ stage: 1, format: 2, items: 0, expected: 12, missing: 3, cause: 19, win32: 1260, changed: false, active: true, ok: false });
  assert.deepEqual([refused[0].slice(0, 2), refused[1]], [['그래도 잠그는 정책: 절전에서 깨어날 때(전원 연결), 절전에서 깨어날 때(배터리), 화면 보호기', 'Windows가 받아들이지 않음: 절전에서 깨어날 때(전원 연결), 절전에서 깨어날 때(배터리)'], true]);
  assert.match(refused[0][2], /1,?260/);
  assert.deepEqual(of({ stage: 2, format: 2, items: 2, dropped: 1, missing: 0, win32: 0, pending: true, ok: true }), [['꺼짐, Windows 설정 2개를 되돌림', '그사이 바뀐 설정 1개는 그대로 둠', '로그아웃한 사람의 설정은 다음 로그인 때 되돌림'], false]);
  assert.deepEqual(of({ stage: 3, format: 6, items: 4, dropped: 0, missing: 0, win32: 0, pending: false, ok: true }), [['Host 제거, Windows 설정 4개를 되돌림'], false]);
  // A lock: how it was found, not who did it.
  assert.match(shown({ stage: 4, format: 3, stale: 1000 }).title, /Windows가 잠김/);
  assert.deepEqual(of({ stage: 4, format: 3, stale: 400, runSeconds: 7, expected: 5, items: 60, cause: 0, active: false }), [['화면이 꺼져 있었음(0.4초째)', '절전에서 깨어난 지 7초', '잠그게 되어 있는 설정: 절전에서 깨어날 때(전원 연결), 자리를 비울 때'], false]);
  assert.deepEqual(of({ stage: 4, format: 1, stale: 60000, expected: 0, cause: 0, active: true }), [['화면이 켜져 있었음(60.0초째)', '자동으로 잠그지 않기가 켜져 있었음'], false]);
  assert.deepEqual(of({ stage: 4, format: 0 }), [[], false], 'a display nobody knows is not guessed at');
});

test('the speaker a Host brings to a desktop without a sound device is told in words; only a desktop left without sound is a problem', () => {
  // Each row as service.hpp recordVirtualSpeaker writes it.
  const values = [{ stage: 1, cause: 1, readyMs: 1740, ok: true }, { stage: 1, cause: 2, readyMs: 320, ok: true },
    { stage: 2, runSeconds: 1260, active: true, changed: false, ok: true }, { stage: 2, runSeconds: 65, active: false, changed: true, ok: true },
    { stage: 3, cause: 1, error: 0, readyMs: 10, ok: false }, { stage: 3, cause: 2, error: 4, readyMs: 900, ok: false }, { stage: 3, cause: 2, error: 20, readyMs: 900, ok: false }, { stage: 3, cause: 3, error: 0, readyMs: 120000, ok: false },
    { stage: 3, cause: 4, error: 0, readyMs: 30000, ok: false }, { stage: 3, cause: 5, error: 0, readyMs: 5000, ok: false }, { stage: 4, cause: 1, ok: false }, { stage: 4, cause: 2, ok: false },
    { stage: 3, cause: 9, error: 99, ok: false }, { stage: 1, cause: 7, ok: true },
    // What never played, from Hosts after 1.1.123: nothing lost, some of it the Host's own, and none of it.
    { stage: 2, runSeconds: 60, active: true, changed: false, items: 0, dropped: 0, stale: 0, ok: true }, { stage: 2, runSeconds: 60, active: true, changed: false, items: 12, dropped: 2400, stale: 400, ok: true },
    { stage: 2, runSeconds: 60, active: false, changed: false, items: 1, dropped: 200, stale: 0, ok: true }]
    .map(row => ({ action: 313, ...row }));
  // The broker keeps every number of such a row.
  for (const row of values) assert.deepEqual(safeHostEvent({ time: '2027-01-01T06:00:00.000Z', event: 'hostAction', values: row }).values, row);
  const rows = hostEntries([{ desktopId: 'pc-1', diagnostics: { version: '1.1.123', events: values.map(row => ({ time: '2027-01-01T06:00:00.000Z', event: 'hostAction', values: row })) } }]);
  assert.equal(rows[0].title, 'Host 작업 · 소리 장치가 없는 데스크톱의 가상 스피커');
  assert.deepEqual(rows.slice(0, 12).map(row => [row.detail, row.failure]), [
    [['가상 스피커를 붙임', '소리 장치가 없었음', '1.7초 만에 소리가 준비됨'], false], [['가상 스피커를 붙임', '지난 연결에 소리 장치가 없어 미리 붙임', '0.3초 만에 소리가 준비됨'], false],
    [['가상 스피커를 뺌', '1,260초 동안 붙어 있었음'], false], [['가상 스피커를 뺌', '65초 동안 붙어 있었음', 'Windows가 이 스피커를 쓰지 않음', '소리 장치가 있어 다음에는 미리 붙이지 않음'], false],
    [['가상 스피커로 소리를 내지 못함', '연결을 시작하지 못함'], true], [['가상 스피커로 소리를 내지 못함', 'USB로 연결하지 못함', '다른 프로그램의 USB 가상 컨트롤러가 설치되어 있음'], true],
    [['가상 스피커로 소리를 내지 못함', 'USB로 연결하지 못함', '장치 연결 통로를 열지 못함'], true], [['가상 스피커로 소리를 내지 못함', 'Windows가 제때 준비하지 못함'], true],
    [['가상 스피커로 소리를 내지 못함', '연결했지만 Windows에 소리 출력이 없음'], true], [['가상 스피커로 소리를 내지 못함', '스트리밍 중에 빠짐'], true],
    [['가상 스피커를 붙일 수 없음', 'USB 드라이버를 쓸 수 없음'], true], [['가상 스피커를 붙일 수 없음', 'Windows 오디오 서비스가 꺼져 있음'], true]]);
  assert.match(rows[12].detail[1], /9/, 'a cause without words stays its number'); assert.match(rows[12].detail[2], /99/); assert.equal(rows[12].failure, true);
  assert.match(rows[13].detail[1], /7/);
  assert.deepEqual(rows.slice(14).map(row => [row.detail, row.failure]), [[['가상 스피커를 뺌', '60초 동안 붙어 있었음'], false], [['가상 스피커를 뺌', '60초 동안 붙어 있었음', '소리가 12번 끊겨 2,400ms를 잃음', '그중 400ms는 Host가 늦음'], false],
    [['가상 스피커를 뺌', '60초 동안 붙어 있었음', '소리가 1번 끊겨 200ms를 잃음', 'Windows가 이 스피커를 쓰지 않음'], false]]);
});

test('the speaker\'s own USB stages (39-41) read as its port and preparation, never as a session reason', () => {
  const told = hostEntries([{ desktopId: 'pc-1', diagnostics: { version: '1.1.123', events: [{ stage: 39, error: 0, expected: 2, ok: true }, { stage: 40, error: 1, ok: false }, { stage: 41, error: 0, ok: true }, { stage: 41, error: 1, ok: true }, { stage: 41, error: 2, ok: true }]
    .map(values => ({ time: '2027-01-01T06:00:00.000Z', event: 'hostAction', values: { action: 250, ...values } })) } }]).map(row => row.detail);
  assert.deepEqual(told, [['소리 장치가 없는 데스크톱에 가상 스피커 연결', '포트 2'], ['가상 스피커 연결 실패', 'USB 드라이버 파일 없음'], ['가상 스피커가 빠짐'], ['가상 스피커가 빠짐', 'Windows가 장치를 놓음'], ['가상 스피커가 빠짐', '빠지지 않아 연결을 끊음']]);
});
