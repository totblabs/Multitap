import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, existsSync } from 'node:fs';
import { hostEntries } from '../admin/js/timeline.js';
import { hostActions, hostUdpProbeText, hostUdpPathText, hostUdpPathReasonText, hostHeldText, hostHeldPartText, hostHeldRequestText, hostSlowCommandText } from '../admin/js/labels.js';

// The Host sources are not part of the Linux QA stage; those cross-checks run where apps/ exists.
const source = name => new URL(`../../apps/windows_host/src/${name}`, import.meta.url);
const hostSources = existsSync(source('udp_media_path.hpp'));

const entries = rows => hostEntries([{ desktopId: 'pve-245', diagnostics: { version: '0.2.128', events: rows.map((values, index) => ({ time: `2026-11-01T10:00:0${index}.000Z`, event: 'hostAction', values })) } }]);

test('The admin console names the UDP relay leg and the path that carries video', () => {
  const [bound, timeout, onUdp, onWss, unknown] = entries([
    { action: 270, stage: 1, error: 0, ok: true }, { action: 270, stage: 4, error: 1, ok: false },
    { action: 271, stage: 1, error: 1, ok: true }, { action: 271, stage: 2, error: 3, ok: false }, { action: 271, stage: 2, error: 99, ok: false }]);
  assert.equal(bound.title, 'Host 작업 · UDP 중계 확인');
  assert.deepEqual(bound.detail, ['중계 서버와 UDP 연결됨', '중계 1번째']);
  assert.deepEqual(timeout.detail, ['중계 서버 응답 없음', '중계 2번째']);
  assert.equal(timeout.failure, true);
  assert.equal(onUdp.title, 'Host 작업 · UDP 영상 경로');
  assert.deepEqual(onUdp.detail, ['UDP로 영상 전송', '양방향 도달 확인']);
  assert.deepEqual(onWss.detail, ['WebSocket으로 영상 전송', '수신 확인이 끊김']);
  assert.equal(onWss.failure, true);
  assert.equal(unknown.detail.length, 2, 'an unknown reason stays visible as its number');
});

test('A pause of the network on the viewing side that ended is named with how long nothing was heard', () => {
  const [paused, held, unmeasured] = entries([
    { action: 271, stage: 3, error: 9, cause: 1059, ok: true }, { action: 271, stage: 3, error: 3, cause: 1, ok: true }, { action: 271, stage: 3, error: 9, cause: 0, ok: true }]);
  assert.deepEqual(paused.detail, ['네트워크가 잠시 멈춰도 UDP 유지', '보는 쪽 네트워크가 멈췄다 돌아옴', '1.1초 동안 응답 없음']);
  assert.notEqual(paused.failure, true);
  assert.deepEqual(held.detail, ['네트워크가 잠시 멈춰도 UDP 유지', '수신 확인이 끊김'], 'the cause of another reason is no length');
  assert.deepEqual(unmeasured.detail, ['네트워크가 잠시 멈춰도 UDP 유지', '보는 쪽 네트워크가 멈췄다 돌아옴']);
});

// return-late-v1 (apps/windows_host/src/udp_return_late.hpp): the way to the viewer worked, its reports came late.
test('A path whose reports alone came late is named: how long video stayed without them, or was away for them', () => {
  const [kept, back, bare] = entries([
    { action: 271, stage: 3, error: 11, cause: 2239, ok: true }, { action: 271, stage: 1, error: 11, cause: 1331, ok: true }, { action: 271, stage: 3, error: 11, cause: 0, ok: true }]);
  assert.deepEqual(kept.detail, ['네트워크가 잠시 멈춰도 UDP 유지', '영상은 제때 갔고 응답만 늦게 옴', '2.2초 동안 응답 없음']);
  assert.notEqual(kept.failure, true);
  assert.deepEqual(back.detail, ['UDP로 영상 전송', '영상은 제때 갔고 응답만 늦게 옴', '잠시 WebSocket으로 보내다 1.3초 뒤 돌아옴']);
  assert.notEqual(back.failure, true);
  assert.deepEqual(bare.detail, ['네트워크가 잠시 멈춰도 UDP 유지', '영상은 제때 갔고 응답만 늦게 옴']);
});

// host-held-v1 (apps/windows_host/src/held_record.hpp): the Host's own stand-still records.
test('A UDP leg whose own thread stood still is named with the gap and how much of it was its own work', () => {
  const [late, bare, none] = entries([
    { action: 271, stage: 3, error: 10, cause: 4801 | 3 << 16, ok: true }, { action: 271, stage: 3, error: 10, cause: 500, ok: true }, { action: 271, stage: 3, error: 10, cause: 0, ok: true }]);
  assert.deepEqual(late.detail, ['네트워크가 잠시 멈춰도 UDP 유지', 'Host의 UDP 전송이 한동안 멈춤', '4.8초 동안', '그중 0.0초는 Host가 보내는 작업에 씀']);
  assert.deepEqual(bare.detail, ['네트워크가 잠시 멈춰도 UDP 유지', 'Host의 UDP 전송이 한동안 멈춤', '0.5초 동안', '그중 0.0초는 Host가 보내는 작업에 씀'], 'no work at all is told too: the thread was not woken');
  assert.deepEqual(none.detail, ['네트워크가 잠시 멈춰도 UDP 유지', 'Host의 UDP 전송이 한동안 멈춤']);
  const [long] = entries([{ action: 271, stage: 3, error: 10, cause: 4801 | 4700 << 16, ok: true }]);
  assert.deepEqual(long.detail.slice(2), ['4.8초 동안', '그중 4.7초는 Host가 보내는 작업에 씀']);
  const [other] = entries([{ action: 271, stage: 3, error: 9, cause: 4801 | 3 << 16, ok: true }]);
  assert.ok(!other.detail.some(text => text.includes('보내는 작업')), 'the packed times belong to reason 10 only');
});

test('The Host that stood still is named: whose wait, how long, and what that stage knows', () => {
  const [tick, pass, wake, relay, relayIdle, more, unknown] = entries([
    { action: 277, stage: 1, ok: false, stale: 8200, expected: 0, cause: 0, items: 0 },
    { action: 277, stage: 2, ok: false, stale: 3200, expected: 3100, cause: 3, items: 0 },
    { action: 277, stage: 3, ok: false, stale: 4800, expected: 0, cause: 0, items: 0 },
    { action: 277, stage: 4, ok: false, stale: 4800, expected: 4700, cause: 0, items: 0 },
    { action: 277, stage: 4, ok: false, stale: 2000, expected: 0, cause: 0, items: 0 },
    { action: 277, stage: 2, ok: false, stale: 9000, expected: 8000, cause: 99, items: 3 },
    { action: 277, stage: 9, ok: false, stale: 1500 }]);
  assert.equal(tick.title, 'Host 작업 · Host가 잠시 멈춤');
  assert.deepEqual(tick.detail, ['화면 상태 갱신이 늦었지만 스트리밍 중이라 그대로 둠', '8.2초 동안']);
  assert.equal(tick.failure, true);
  assert.deepEqual(pass.detail, ['서비스 작업 한 바퀴가 오래 걸림', '3.2초 동안', '가장 오래 걸린 단계: 가상 디스플레이 관리 3.1초']);
  assert.deepEqual(wake.detail, ['서비스가 한동안 실행되지 못함', '4.8초 동안']);
  assert.deepEqual(relay.detail, ['스트리밍 작업에서 한동안 아무것도 오지 않음', '4.8초 동안', '그중 4.7초는 Host가 앞의 것을 넘기는 데 씀']);
  assert.deepEqual(relayIdle.detail, ['스트리밍 작업에서 한동안 아무것도 오지 않음', '2.0초 동안', '그중 0.0초는 Host가 앞의 것을 넘기는 데 씀']);
  assert.deepEqual(more.detail, ['서비스 작업 한 바퀴가 오래 걸림', '9.0초 동안', '가장 오래 걸린 단계: 99 8.0초', '그 사이 3번 더 있었음'], 'an unknown part stays visible as its number');
  assert.deepEqual(unknown.detail, ['단계 9', '1.5초 동안'], 'an unknown stage stays visible as its number');
});

test('A command the stream worker left waiting, and one that kept it, are named', () => {
  const [queue, request, odd, scale, command, other, empty] = entries([
    { action: 277, stage: 5, ok: false, stale: 2900, expected: 41, cause: 0, items: 0 },
    { action: 277, stage: 6, ok: false, stale: 1800, expected: 0, cause: 2, items: 0 },
    { action: 277, stage: 6, ok: false, stale: 1800, expected: 0, cause: 77, items: 0 },
    { action: 200, stage: 255, ok: true, error: 2838 },
    { action: 200, stage: 256, ok: true, error: (3 << 24) | 1250 },
    { action: 200, stage: 256, ok: true, error: 200 * 2 ** 24 + 700 },
    { action: 200, stage: 256, ok: true, error: 0 }]);
  assert.deepEqual(queue.detail, ['스트리밍 작업이 명령을 한동안 가져가지 않음', '2.9초 동안', '뒤에 기다린 명령 41개']);
  assert.deepEqual(request.detail, ['앱의 요청 하나를 처리하는 데 오래 걸림', '1.8초 동안', '요청: 화면 크기 변경']);
  assert.deepEqual(odd.detail.at(-1), '요청: 77', 'an unknown request stays visible as its number');
  assert.deepEqual(scale.detail, ['Windows 배율을 바꾸는 데 2.8초 걸림']);
  assert.notEqual(scale.failure, true, 'a slow change of the scale is no failed start');
  assert.deepEqual(command.detail, ['명령 하나에 1.3초 걸림: 클립보드']);
  assert.deepEqual(other.detail, ['명령 하나에 0.7초 걸림: 200'], 'an unknown command stays visible as its number');
  assert.ok(!empty.detail.some(text => text.includes('명령')), 'an empty record stays as its numbers');
});

test('A stream of several monitors and the first moments of a Host are told in words', () => {
  const [start, run, settled, came, none, stream, count, activation] = entries([
    { action: 200, stage: 257, ok: false, error: 26 }, { action: 200, stage: 258, ok: false, error: 0 }, { action: 200, stage: 259, ok: true, error: 113 },
    { action: 302, stage: 1, ok: true, stale: 1325 }, { action: 302, stage: 1, ok: false, stale: 5010 },
    { action: 220, stage: 6, ok: true, stale: 700 }, { action: 220, stage: 7, ok: true, stale: 1100 }, { action: 301, stage: 1, ok: false, cause: 246, pending: true }]);
  assert.equal(start.detail[0], '여러 모니터 스트리밍이 시작하다가 끝남'); assert.equal(start.detail.length, 2); assert.equal(start.failure, true);
  assert.deepEqual(run.detail, ['여러 모니터 스트리밍이 도중에 끝남']);
  assert.deepEqual(settled.detail, ['Windows가 모니터를 놓기를 0.1초 기다렸다가 시작']); assert.notEqual(settled.failure, true);
  assert.equal(came.title, 'Host 작업 · 시작할 때 바탕 화면을 기다림'); assert.deepEqual(came.detail, ['환영 화면이 1.3초 뒤에 걷힘']);
  assert.deepEqual(none.detail, ['5.0초를 기다려도 바탕 화면이 나오지 않음']); assert.notEqual(none.failure, true, 'a desktop that does not show yet is no fault');
  assert.deepEqual(stream.detail, ['새 연결이 화면 확인을 0.7초 기다림']); assert.deepEqual(count.detail, ['모니터 수 변경이 화면 확인을 1.1초 기다림']);
  assert.equal(activation.title, 'Host 작업 · 가상 화면 켜기가 끝나지 않음'); assert.equal(activation.failure, true);
});

// display_call_watch.hpp: call | phase (2 = the stream was ending) << 5 | came back << 7 | ms << 8; and a restore without an answer (214 cause).
test('A call of Windows that the stream worker waits for is told in words, as a problem only while it stands', () => {
  const [stands, back, start, unknown, never, silent, answered] = entries([
    { action: 200, stage: 262, ok: false, error: 11 | 2 << 5 | 3000 << 8 }, { action: 200, stage: 262, ok: true, error: 11 | 2 << 5 | 128 | 10204 << 8 },
    { action: 200, stage: 262, ok: true, error: 10 | 128 | 10040 << 8 }, { action: 200, stage: 262, ok: false, error: (31 | 1 << 5 | 0xffffff << 8) >>> 0 },
    { action: 214, stage: 0, ok: false, cause: 1, error: 0 }, { action: 214, stage: 0, ok: false, cause: 2, error: 0 }, { action: 214, stage: 5, ok: false, cause: 0, error: 87 }]);
  assert.deepEqual(stands.detail, ['Windows가 3.0초째 답하지 않음: 화면 배치 바꾸기', '연결을 끝내는 중']); assert.equal(stands.failure, true);
  assert.deepEqual(back.detail, ['Windows가 10.2초 만에 답함: 화면 배치 바꾸기', '연결을 끝내는 중']); assert.notEqual(back.failure, true);
  assert.deepEqual(start.detail, ['Windows가 10.0초 만에 답함: 화면 배치 확인']); assert.notEqual(start.failure, true);
  assert.deepEqual(unknown.detail, ['Windows가 16777.2초째 답하지 않음: 31'], 'a number that this page does not know yet stays a number');
  assert.deepEqual(never.detail, ['도우미가 시작되지 못함: Windows의 화면 부분이 멈췄을 수 있음']); assert.equal(never.failure, true);
  assert.deepEqual(silent.detail, ['도우미가 시작됐지만 답하지 않음']); assert.equal(silent.failure, true);
  assert.ok(!answered.detail.some(text => text.includes('도우미')), 'a restore that answered keeps its own numbers');
});

// host 1.1.108: a graphics driver that restarted (200 stage 261), monitors that came during a stream (200 stage 263, and items of 214
// and 280 stage 3), a locked PC's own monitor (215 stages 3 and 4) and a hung Print Spooler (242 stage 35).
test('A driver reset, monitors that came, a locked PC and a hung spooler are told in words', () => {
  const [found, reset, came, plain, taken, refused, back, silent, answered, late] = entries([
    { action: 200, stage: 263, ok: true, error: 1 },
    { action: 200, stage: 261, ok: false, error: 0x887a0006 }, { action: 214, stage: 0, ok: true, error: 0, stale: 0, items: 1 }, { action: 214, stage: 0, ok: true, error: 0, stale: 0, items: 0 },
    { action: 215, stage: 3, ok: true, cause: 2, error: 0, changed: true }, { action: 215, stage: 3, ok: false, cause: 1, error: 1, changed: false }, { action: 215, stage: 4, ok: true },
    { action: 242, stage: 35, ok: false, error: 1 }, { action: 242, stage: 35, ok: true, error: 1, expected: 42 }, { action: 242, stage: 35, ok: false, error: 2 }]);
  assert.deepEqual(found.detail, ['스트리밍 중에 모니터 1대가 새로 켜짐']); assert.notEqual(found.failure, true);
  assert.deepEqual(reset.detail, ['그래픽 장치가 다시 시작되어 화면 캡처를 새로 시작함', '오류 번호 0x887a0006']);
  assert.equal(came.detail[0], '스트리밍 중에 켜진 모니터 1대도 함께 켬'); assert.notEqual(came.failure, true);
  assert.ok(!plain.detail.some(text => text.includes('모니터') || text.includes('items')), 'a restore without such a monitor does not speak of one');
  assert.deepEqual(taken.detail, ['모니터에 로그인 화면이 보이게 가상 화면을 뺌', 'Windows 잠김']);
  assert.deepEqual(refused.detail, ['모니터에 로그인 화면이 보이게 가상 화면을 빼지 못함', '화면이 다른 작업에 쓰이는 중', 'Windows에 로그인한 사람 없음']);
  assert.deepEqual(back.detail, ['로그인하거나 잠금을 풀어 가상 화면을 되돌림']);
  assert.deepEqual(silent.detail, ['인쇄 스풀러가 답하지 않음']); assert.equal(silent.failure, true);
  assert.deepEqual(answered.detail, ['인쇄 스풀러가 42초 만에 답함']); assert.notEqual(answered.failure, true);
  assert.deepEqual(late.detail, ['인쇄 스풀러가 답하지 않음']);
});

// host 1.1.110: the worker of an administrator's desktop without the ordinary token (worker_service_binding.hpp workerSelectionToken).
test('A stream from which no file can be copied is told in words', () => {
  const [missing, wrong] = entries([{ action: 200, stage: 264, ok: false, error: 1 }, { action: 200, stage: 264, ok: false, error: 2 }]);
  for (const entry of [missing, wrong]) { assert.equal(entry.detail[0], '이 연결에서는 데스크톱의 파일을 복사하지 못함: 로그인한 사용자의 권한을 얻지 못함'); assert.equal(entry.failure, true); }
  assert.deepEqual([missing.detail[1], wrong.detail[1]], ['오류 번호 1', '오류 번호 2']);
});

// layout_keep.hpp: result (2 put back, 4 failed) | place (1 start, 2 running, + 8 only a monitor beside the stream) << 4 | asks << 8 | ms << 16.
test('A layout that Windows changed under a stream or a monitor count is told in words', () => {
  const [back, kept, off, left, counted, none] = entries([
    { action: 200, stage: 260, ok: true, error: 2 | 2 << 4 | 1 << 8 | 336 << 16 }, { action: 200, stage: 260, ok: false, error: (4 | 1 << 4 | 3 << 8 | 40000 << 16) >>> 0 },
    { action: 200, stage: 260, ok: true, error: 2 | 10 << 4 | 1 << 8 | 210 << 16 }, { action: 200, stage: 260, ok: false, error: 4 | 10 << 4 | 1 << 8 | 1000 << 16 },
    { action: 212, stage: 412, ok: true, error: 1 }, { action: 200, stage: 260, ok: true, error: 0 }]);
  assert.deepEqual(back.detail, ['Windows가 바꾼 화면 배치를 0.3초 만에 되돌림']); assert.notEqual(back.failure, true);
  assert.deepEqual(kept.detail, ['Windows가 바꾼 화면 배치를 되돌리지 못함(40.0초)']); assert.equal(kept.failure, true);
  assert.deepEqual(off.detail, ['스트리밍 화면 옆에 켜진 모니터를 다시 끔']); assert.notEqual(off.failure, true);
  assert.deepEqual(left.detail, ['스트리밍 화면 옆에 켜진 모니터를 그대로 둠']); assert.notEqual(left.failure, true, 'a monitor beside the stream takes nothing from it');
  assert.deepEqual(counted.detail, ['Windows가 화면을 다시 바꿔 1번 더 맞춤']); assert.notEqual(counted.failure, true);
  assert.ok(!none.detail.some(text => text.includes('배치')), 'an empty record stays as its numbers');
});

test('The command and request labels cover what the Host records', { skip: !hostSources }, () => {
  const held = readFileSync(source('held_record.hpp'), 'utf8'), commands = readFileSync(source('worker_commands.hpp'), 'utf8'), stages = readFileSync(source('stream_prepare_diagnostics.hpp'), 'utf8');
  assert.match(held, /`cause`: 1 sign-in, 2 a resize, 3 input,\r?\n\/\/ +4 a game controller, 5 anything else/);
  assert.equal(Object.keys(hostHeldRequestText).length, 5);
  assert.match(commands, /return code << 24 \| uint32_t\(ms > 0xffffffu \? 0xffffffu : ms\);/);
  const codes = [...new Set([...commands.slice(commands.indexOf('inline uint32_t slowCommandCode')).split('\n}')[0].matchAll(/return (\d+);/g)].map(match => Number(match[1])))].filter(code => code);
  assert.deepEqual(codes.sort((a, b) => a - b), Object.keys(hostSlowCommandText).map(Number));
  assert.match(stages, /displayScaleSlowStage=55,slowCommandStage=56,trackSettledStage=59;/);
  assert.match(stages, /trackCaptureStartStage=57,trackCaptureRunStage=58;/);
});

test('The stand-still labels cover every stage and part the Host records', { skip: !hostSources }, () => {
  const numbers = (text, pattern) => [...text.match(pattern)[1].matchAll(/=\s*(\d+)/g)].map(match => Number(match[1]));
  const held = readFileSync(source('held_record.hpp'), 'utf8'), loop = readFileSync(source('service_loop_guard.hpp'), 'utf8');
  assert.match(held, /heldAction=277;/);
  const stages = numbers(held, /enum class HeldStage:uint32_t\{([^}]*)\}/), parts = numbers(loop, /enum class ServiceLoopPart : uint32_t \{([^}]*)\}/);
  assert.deepEqual(stages, [1, 2, 3, 4, 5, 6]);
  assert.equal(parts.length, 13);
  for (const stage of stages) assert.ok(hostHeldText[stage], `held stage ${stage} has no label`);
  for (const part of parts) assert.ok(hostHeldPartText[part], `loop part ${part} has no label`);
  assert.equal(Object.keys(hostHeldText).length, stages.length, 'a label names a stage the Host does not record');
  assert.equal(Object.keys(hostHeldPartText).length, parts.length, 'a label names a part the Host does not record');
  assert.ok(hostActions[277]);
});

// arrival_frame_rate.hpp: what the encoder is told for the desktop's own frame rate.
test('The frame rate an encoder is told for its desktop is named with what the Host saw', () => {
  const [lowered, paced, top, other, empty] = entries([
    { action: 200, stage: 254, error: 60 | 113 << 8 | 60 << 16 | 60 << 24, ok: true },
    { action: 200, stage: 254, error: 113 | 113 << 8 | 62 << 16 | 118 << 24, ok: true },
    { action: 200, stage: 254, error: 4294963440, ok: true },
    { action: 200, stage: 253, error: 60 | 113 << 8, ok: true },
    { action: 200, stage: 254, error: 0, ok: true }]);
  assert.equal(lowered.title, 'Host 작업 · 스트리밍 준비');
  assert.deepEqual(lowered.detail, ['데스크톱 프레임률에 맞춤: 인코더 60fps (전송 113fps)', '최근 1초에 최대 60장, 가장 빠른 4장은 60fps']);
  assert.notEqual(lowered.failure, true);
  assert.deepEqual(paced.detail, ['전송 프레임률 그대로: 113fps', '최근 1초에 최대 62장, 가장 빠른 4장은 118fps']);
  assert.deepEqual(top.detail, ['전송 프레임률 그대로: 240fps', '최근 1초에 최대 255장, 가장 빠른 4장은 255fps'], 'a record above 2^31 is read as unsigned');
  assert.ok(!other.detail.some(text => text.includes('프레임률')), 'another stage of the same action is not read as this record');
  assert.ok(!empty.detail.some(text => text.includes('프레임률')), 'an empty record stays as its numbers');
});

test('The frame rate label reads the stage the Host records', { skip: !hostSources }, () => {
  const rule = readFileSync(source('arrival_frame_rate.hpp'), 'utf8');
  assert.match(rule, /arrivalRateRecordStage = 54;/);
  assert.match(rule, /arrivalRunFrames = 4,/, 'the label names the fastest four pictures');
  assert.match(rule, /uint32_t\(std::clamp\(told, 0, 255\)\) \| uint32_t\(std::clamp\(paced, 0, 255\)\) << 8 \| std::min<uint32_t>\(all\.sustained, 255\) << 16 \| std::min<uint32_t>\(all\.run, 255\) << 24;/);
});

// path-edge-v1 (apps/windows_host/src/path_edge_record.hpp): a stream on a link that carries less than it would use.
test('A rate that stepped back at the limit of its path is named with the rate it left and the queue', () => {
  const [first, minute, bare] = entries([
    { action: 278, ok: true, expected: 28300, stale: 14, items: 0 }, { action: 278, ok: true, expected: 31040, stale: 22, items: 11 }, { action: 278, ok: true, expected: 0 }]);
  assert.equal(first.title, 'Host 작업 · 회선 한계에서 전송률을 낮춤');
  assert.deepEqual(first.detail, ['28.3Mbps에서 한 걸음 물러남', '그때 회선에 밀린 지연 14ms']);
  assert.notEqual(first.failure, true, 'the rule at work is no failure');
  assert.deepEqual(minute.detail, ['31.0Mbps에서 한 걸음 물러남', '그때 회선에 밀린 지연 22ms', '그 사이 11번 더 있었음']);
  assert.deepEqual(bare.detail, [], 'a row without its numbers shows none');
});

test('The label of a rate at its path limit reads what the Host records', { skip: !hostSources }, () => {
  const record = readFileSync(source('path_edge_record.hpp'), 'utf8'), agent = readFileSync(source('agent.hpp'), 'utf8');
  assert.match(record, /pathEdgeAction = 278\b/);
  assert.match(record, /Row \{ uint32_t kbps = 0, queueMs = 0, more = 0, noiseMs = 0;/);
  assert.match(agent, /\{"action",pathEdgeAction\},\{"ok",true\},\{"expected",row\.kbps\},\{"stale",row\.queueMs\},\{"items",row\.more\}/);
  assert.ok(hostActions[278]);
});

// path-floor-v1 (the same record): the path became longer, and no cut of the rate could change that.
test('A rate restored on a path that became longer is named with how much longer', () => {
  const [longer, varies, bare] = entries([
    { action: 287, ok: true, expected: 24000, stale: 80, items: 0, format: 0 }, { action: 287, ok: true, expected: 9800, stale: 31, items: 2, format: 14 }, { action: 287, ok: true }]);
  assert.equal(longer.title, 'Host 작업 · 길어진 회선의 지연을 새 기준으로 삼음');
  assert.deepEqual(longer.detail, ['회선 지연이 80ms 길어진 채로 이어짐', '목표 24.0Mbps']);
  assert.notEqual(longer.failure, true, 'the rule at work is no failure');
  assert.deepEqual(varies.detail, ['회선 지연이 31ms 길어진 채로 이어짐', '목표 9.8Mbps', '회선 지연이 저절로 14ms씩 오르내림', '그 사이 2번 더 있었음']);
  assert.deepEqual(bare.detail, [], 'a row without its numbers shows none');
});

test('The label of a longer path reads what the Host records', { skip: !hostSources }, () => {
  const record = readFileSync(source('path_edge_record.hpp'), 'utf8'), agent = readFileSync(source('agent.hpp'), 'utf8');
  assert.match(record, /pathFloorAction = 287;/);
  assert.match(agent, /\{"action",pathFloorAction\},\{"ok",true\},\{"expected",row\.kbps\},\{"stale",row\.queueMs\},\{"items",row\.more\},\{"format",row\.noiseMs\}/);
  assert.ok(hostActions[287]);
});

// office-rate-v1 (apps/windows_host/src/office_rate_record.hpp): a desktop at work, whose pages set the rate.
test('A rate set by screen changes is named with where it went and why', () => {
  const [raised, narrow, full, bare] = entries([
    { action: 283, ok: true, expected: 18400, stale: 8000, format: 0, items: 2, cause: 0, error: 0 },
    { action: 283, ok: true, expected: 9900, stale: 10200, format: 12400, items: 0, cause: 3, error: 0 },
    { action: 283, ok: true, expected: 8000, stale: 8000, format: 0, items: 0, cause: 0, error: 4 }, { action: 283, ok: true }]);
  assert.equal(raised.title, 'Host 작업 · 화면 전환에 맞춰 전송률 조절');
  assert.deepEqual(raised.detail, ['목표 8.0 → 18.4Mbps', '화면이 바뀔 때 회선 여유를 확인해 올림 2번']);
  assert.deepEqual(narrow.detail, ['목표 10.2 → 9.9Mbps', '한꺼번에 보내는 속도를 회선에 맞춰 낮춤 3번 (지금 12.4Mbps)']);
  assert.deepEqual(full.detail, ['목표 8.0 → 8.0Mbps', '보낼 것이 잠깐 밀렸지만 회선에 여유가 있어 그대로 둠 4번']);
  assert.notEqual(raised.failure, true, 'the rule at work is no failure');
  assert.deepEqual(bare.detail, [], 'a row without its numbers shows none');
});

test('The label of a rate set by screen changes reads what the Host records', { skip: !hostSources }, () => {
  const record = readFileSync(source('office_rate_record.hpp'), 'utf8'), agent = readFileSync(source('agent.hpp'), 'utf8');
  assert.match(record, /officeRateAction = 283;/);
  assert.match(agent, /\{"action",officeRateAction\},\{"ok",true\},\{"expected",row\.kbps\},\{"stale",row\.fromKbps\},\{"format",row\.paceKbps\},\{"items",row\.proofs\},\{"cause",row\.pacings\},\{"error",row\.backlogs\}/);
  assert.ok(hostActions[283]);
});

// card-watch-v1 (apps/windows_host/src/card_watch.hpp): where a pause of the path was held.
test('The network card during a pause is told with its own counts and the stream\'s', () => {
  const [held, full, bare] = entries([
    { action: 284, ok: true, expected: 1200, items: 18, stale: 600, kib: 10, format: 703, missingOwned: 0, missing: 540, dropped: 6, cause: 6 },
    { action: 284, ok: true, expected: 2000, items: 90000, stale: 5000, kib: 220000, format: 400, missingOwned: 2, missing: 30, dropped: 0, cause: 6 }, { action: 284, ok: true }]);
  assert.equal(held.title, 'Host 작업 · 끊긴 동안의 네트워크 카드');
  assert.deepEqual(held.detail, ['보고가 끊긴 1.2초 동안', '카드가 받음 18개 0.1Mbps (이 연결 0개)', '카드가 보냄 600개 4.8Mbps (이 연결 540개)', '카드가 버리거나 오류 낸 것 6개']);
  assert.equal(full.detail[1], '카드가 받음 90000개 901.1Mbps (이 연결 2개)'); assert.equal(full.detail.length, 3);
  assert.deepEqual(bare.detail, [], 'a row without its numbers shows none');
});

test('The label of the network card during a pause reads what the Host records', { skip: !hostSources }, () => {
  const watch = readFileSync(source('card_watch.hpp'), 'utf8'), agent = readFileSync(source('agent.hpp'), 'utf8');
  assert.match(watch, /cardWatchAction = 284;/);
  assert.match(agent, /\{"action",cardWatchAction\},\{"ok",true\},\{"expected",gap\.milliseconds\},\{"items",gap\.packetsIn\},\{"stale",gap\.packetsOut\},\{"kib",gap\.kibIn\},\{"format",gap\.kibOut\},\{"missingOwned",gap\.ownIn\},\{"missing",gap\.ownOut\},\{"dropped",gap\.lost\},\{"cause",gap\.type\}/);
  assert.ok(hostActions[284]);
});

// refresh-ceiling-v1 (apps/windows_host/src/refresh_ceiling.hpp): the highest frame rate the Host says its encoder takes.
test('The encoder\'s highest frame rate is named with what the Host tells from then on', () => {
  const [saved, first, changed, same, failed, lost, cut, cutEmpty, card, processor, unknown] = entries([
    { action: 279, stage: 1, ok: true, expected: 113 }, { action: 279, stage: 2, ok: true, expected: 113, stale: 0 },
    { action: 279, stage: 2, ok: true, expected: 90, stale: 113 }, { action: 279, stage: 2, ok: true, expected: 113, stale: 113 },
    { action: 279, stage: 3, ok: false, expected: 113 }, { action: 279, stage: 3, ok: false, expected: 0 },
    { action: 279, stage: 4, ok: true, expected: 113 }, { action: 279, stage: 4, ok: true, expected: 0 },
    { action: 279, stage: 5, ok: true, expected: 120, stale: 60 }, { action: 279, stage: 5, ok: true, expected: 60, stale: 120 }, { action: 279, stage: 9, ok: true, expected: 113 }]);
  assert.equal(saved.title, 'Host 작업 · 인코더 최고 프레임률');
  assert.deepEqual(saved.detail, ['저장해 둔 값으로 시작: 113fps']);
  assert.deepEqual(first.detail, ['측정함: 113fps']);
  assert.deepEqual(changed.detail, ['측정함: 90fps', '그 전에 알리던 값 113fps']);
  assert.deepEqual(same.detail, ['측정함: 113fps'], 'a confirmed value is not shown twice');
  assert.deepEqual(failed.detail, ['측정하지 못함', '알리는 값은 113fps 그대로']);
  assert.equal(failed.failure, true);
  assert.deepEqual(lost.detail, ['측정하지 못함', '아는 값이 없어 60fps로 알림']);
  assert.deepEqual(cut.detail, ['연결이 시작되어 측정을 멈춤', '알리는 값은 113fps 그대로']);
  assert.notEqual(cut.failure, true, 'a stream that began is no failure');
  assert.deepEqual(cutEmpty.detail, ['연결이 시작되어 측정을 멈춤', '아는 값이 없어 60fps로 알림']);
  assert.deepEqual(card.detail, ['그래픽 카드가 화면을 만들었음: 120fps까지 알림', '그 전에 알리던 값 60fps']);
  assert.deepEqual(processor.detail, ['프로세서가 화면을 만들었음: 60fps까지 알림', '그 전에 알리던 값 120fps']);
  assert.equal(unknown.detail.length, 1, 'an unknown stage stays visible as its number');
});

test('The label of the encoder\'s highest frame rate reads what the Host records', { skip: !hostSources }, () => {
  const rule = readFileSync(source('refresh_ceiling.hpp'), 'utf8'), service = readFileSync(source('service.hpp'), 'utf8');
  assert.match(rule, /refreshCeilingAction = 279;/);
  assert.match(rule, /record\(1, true, saved->rate, 0\);/);
  assert.match(rule, /record\(2, true, rate, previous\);/);
  assert.match(rule, /record\(3, false, told\(triedKey_\), 0\);/);
  assert.match(rule, /record\(4, true, told\(triedKey_\), 0\);/);
  assert.match(rule, /record\(5, true, rate, previous\);/);
  assert.match(service, /if\(stage==2\|\|stage==5\)recordHostEvent\("hostAction",\{\{"action",refreshCeilingAction\},\{"stage",stage\},\{"ok",ok\},\{"expected",rate\},\{"stale",previous\}\}\);/);
  assert.match(service, /else recordHostEvent\("hostAction",\{\{"action",refreshCeilingAction\},\{"stage",stage\},\{"ok",ok\},\{"expected",rate\}\}\);/);
  assert.ok(hostActions[279]);
});

test('Host codes without a detail formatter still get a name', () => {
  for (const action of [211, 217, 262, 263, 264]) assert.ok(hostActions[action], `hostAction ${action} has no label`);
});

test('The UDP labels cover every code the Host records', { skip: !hostSources }, () => {
  const path = readFileSync(source('udp_media_path.hpp'), 'utf8'), probe = readFileSync(source('udp_probe.hpp'), 'utf8');
  const reasons = [...path.match(/enum UdpPathReason:uint32_t\{([^}]*)\}/)[1].matchAll(/=(\d+)/g)].map(match => Number(match[1]));
  assert.ok(reasons.length >= 8);
  for (const reason of reasons) assert.ok(hostUdpPathReasonText[reason], `path reason ${reason} has no label`);
  for (const stage of [...path.match(/udpPathAction=271,([^;]*);/)[1].matchAll(/=(\d+)/g)].map(match => Number(match[1]))) assert.ok(hostUdpPathText[stage], `path stage ${stage} has no label`);
  for (const stage of [...probe.match(/udpProbeAction=270,([^;]*);/)[1].matchAll(/=(\d+)/g)].map(match => Number(match[1]))) assert.ok(hostUdpProbeText[stage], `probe stage ${stage} has no label`);
});
