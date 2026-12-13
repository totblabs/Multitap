import test from 'node:test';
import assert from 'node:assert/strict';
import {parseHTML} from 'linkedom';
import {hostEntries} from '../admin/js/timeline.js';
import {displayPanel} from '../admin/js/hosts.js';
import {safeHostEvent} from '../src/host-diagnostics.mjs';

const at = '2026-11-04T09:42:43.406Z';
const event = values => ({time: at, event: 'hostAction', values: Object.freeze(values)});
const entries = events => hostEntries([{desktopId: 'fixture-pc', diagnostics: {version: '1.0.12', events}}]);

test('render observations name adapter IDs without turning software composition into a failed operation', () => {
  const rows = [
    event({action: 211, ok: false, stage: 5140, expected: 140, error: 4318, missing: 6968}),
    event({action: 211, ok: true, stage: 4318, expected: 6968, error: 4318, missing: 6968}),
    event({action: 211, ok: false, stage: 0, expected: 0, error: 1, missing: 0}),
    event({action: 211, ok: false, stage: 0x23ab, expected: 0xffff, error: 0, missing: 0}),
  ];
  const original = JSON.stringify(rows);
  const rendered = entries(rows);
  assert.match(rendered[0].detail.join(' '), /Microsoft/);
  assert.match(rendered[0].detail.join(' '), /NVIDIA/);
  assert.match(rendered[0].detail.join(' '), /1B38/i);
  assert.match(rendered[2].detail.join(' '), /관찰 안 됨/);
  assert.match(rendered[2].detail.join(' '), /조회 못함/);
  assert.match(rendered[3].detail.join(' '), /23AB/i);
  for (const row of rendered) {
    assert.equal(row.failure, false, 'ok describes the observed compositor adapter, not operation failure');
    assert.match(row.title, /렌더링 GPU/);
    assert.doesNotMatch(row.detail.join(' '), /오류 번호|인코더 사용|H\.264 출력 확인/);
  }
  assert.equal(JSON.stringify(rows), original, 'original observations stay intact');
});

test('real drive, USB and display failures keep their failure status and cause', () => {
  const [drive, usb, display] = entries([
    event({action: 247, stage: 3, ok: false, error: 3, cause: 5}),
    event({action: 250, stage: 24, ok: false, error: 32, expected: 0x030001}),
    event({action: 214, stage: 8, ok: false, error: 87, missing: 1}),
  ]);
  assert.ok([drive, usb, display].every(row => row.failure === true));
  assert.match(drive.detail.join(' '), /드라이브 연결 실패/);
  assert.match(drive.detail.join(' '), /Windows 오류 5/);
  assert.match(usb.title, /USB/);
  assert.match(display.detail.join(' '), /87/);
});

test('Drive channel close reasons keep the Host code and failure status in Korean', () => {
  // hostAction 247 stage 5. Older Hosts used 99 for any unlisted reason.
  for (const [error, label] of [
    [0, null], [6, '세션 종료'], [7, '연결 끊김'], [8, '응답 시간 초과'], [12, '드라이브 도우미 실패'],
    [13, '스트림 연결 일시 중단'],
    [14, '드라이브 채널 연결 대기 시간 초과'],
    [15, '드라이브 공유를 사용할 수 없음'],
    [16, '연결 불가 또는 메시지 크기·전송 대기량 한도 초과'],
    [17, '초당 메시지 수 또는 전송량 한도 초과'],
    [18, '요청 수·항목 수 또는 데이터 크기 한도 초과'],
    [19, '요청 또는 응답 순서 오류'],
    [20, 'Windows 로그인 단계 변경'],
    [21, '서버 종료 중'],
    [99, '오류 번호 99'], [123, '오류 번호 123'],
  ]) {
    const ok = error === 0 || error === 6;
    const record = safeHostEvent(event({action: 247, stage: 5, error, ok}));
    const [row] = entries([record]);
    assert.deepEqual(row.detail, ['드라이브 채널 종료', label].filter(Boolean));
    assert.equal(row.failure, !ok);
    assert.equal(record.values.error, error);
  }
});

test('Host diagnostic history uses the same semantic description and retains explicit raw fields', () => {
  const previous = globalThis.document;
  const previousNode = globalThis.Node;
  const {document, Node} = parseHTML('<html><body></body></html>');
  globalThis.document = document;
  globalThis.Node = Node;
  try {
    const events = [event({action: 211, ok: false, stage: 5140, expected: 140, error: 4318, missing: 6968}),
      event({action: 253, stage: 10, ok: true, error: 2, items: 0, format: 0, cause: 0, win32: 0}),
      event({action: 247, stage: 5, ok: false, error: 13})];
    const report = {version: '1.0.12', display: {observed: true, monitorCount: 1, width: 1920, height: 1080, reason: ''}, native: {available: false}, events};
    const ctx = {resource: () => ({value: {connected: true, supported: true, receivedAt: at, stale: false, report}})};
    const node = displayPanel(ctx, {id: 'fixture-pc', kind: 'pc', host: {capabilities: {}}, display: {}});
    const rows = node.querySelectorAll('.event-list > li');
    assert.equal(rows.length, 3);
    assert.match(rows[0].querySelector('strong').textContent, /렌더링 GPU/);
    const descriptions = [...rows].map(row => row.querySelector('.host-event-description').textContent);
    assert.match(descriptions[0], /Microsoft/);
    assert.match(descriptions[0], /NVIDIA/);
    assert.doesNotMatch(descriptions.join(' '), /오류 번호 4318|오류 번호: 4318|오류 번호 2|오류 번호: 2/);
    assert.ok([...rows].every(row => row.querySelector('details summary').textContent === '진단 원본'));
    assert.match(rows[0].querySelector('details code').textContent, /error=4318/);
    assert.equal(descriptions[2], '드라이브 채널 종료 · 스트림 연결 일시 중단');
    assert.match(rows[2].querySelector('details code').textContent, /\berror=13\b/);
  } finally {
    if (previous === undefined) delete globalThis.document;
    else globalThis.document = previous;
    if (previousNode === undefined) delete globalThis.Node;
    else globalThis.Node = previousNode;
  }
});
