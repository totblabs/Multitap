// host-update-batch-v1: every chosen desktop goes in one request, so all of
// them start together and the window has nothing left to send.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/bulk_host_updates.dart';
import 'package:multitap_client/models/desktop_machine.dart';

import 'bulk_host_update_dialog_test.dart' show openBulk;
import 'bulk_host_updates_test.dart';

class BatchCall {
  BatchCall(this.ids, this.version, this.disconnect);
  final List<String> ids;
  final String version;
  final bool disconnect;
}

/// The broker's batch request; a desktop without an entry in [refusals] is
/// started ("accepted"). [handler] replaces the whole answer.
class FakeBatchApi extends FakeBulkApi implements HostUpdateBatchBrokerApi {
  final batches = <BatchCall>[];
  final refusals = <String, HostUpdateBatchResult>{};
  Future<Map<String, HostUpdateBatchResult>> Function(
    BatchCall call,
    int index,
  )?
  batchHandler;
  @override
  bool hostUpdateBatch = true;
  @override
  Future<Map<String, HostUpdateBatchResult>> requestHostUpdates(
    String token,
    List<String> desktopIds,
    String version, {
    bool disconnectSessions = false,
  }) async {
    tokensMatched &= token == 'in-memory-token';
    final call = BatchCall(List.of(desktopIds), version, disconnectSessions);
    batches.add(call);
    if (batchHandler != null) return batchHandler!(call, batches.length - 1);
    return {
      for (final id in desktopIds)
        id:
            refusals[id] ??
            HostUpdateBatchResult.started(
              bulkState(batch: true, operation: bulkOperation('accepted')),
            ),
    };
  }
}

List<DesktopMachine> batchMachines(int count, {bool batch = true}) => [
  for (var index = 0; index < count; index++)
    bulkMachine('pve-${200 + index}', state: bulkState(batch: batch)),
];

/// The real pace (3.1 s between requests, 60 s after a limiter refusal) on a
/// clock that only a pause moves: [pauses] is every wait the controller asked for.
BulkHostUpdateController pacedController(
  FakeBatchApi api,
  List<DesktopMachine> machines,
  List<Duration> pauses, {
  Completer<void>? hold,
  Duration timeout = const Duration(seconds: 35),
}) {
  var elapsed = Duration.zero;
  return BulkHostUpdateController(
    api: api,
    token: 'in-memory-token',
    release: bulkRelease,
    assignedMachines: machines,
    requestTimeout: timeout,
    elapsed: () => elapsed,
    pause: (duration) async {
      pauses.add(duration);
      if (hold != null) await hold.future;
      elapsed += duration;
    },
  );
}

void main() {
  test('Twenty-two desktops start with one request and no wait between them', () async {
    final api = FakeBatchApi(), pauses = <Duration>[];
    final c = pacedController(api, batchMachines(22), pauses);
    c.selectAll(true);
    final states = <(bool, bool, int)>[];
    c.addListener(() => states.add((c.submitting, c.stoppable, c.pendingCount)));
    await c.submitSelected();
    expect(api.batches.length, 1);
    expect(api.batches.single.ids, [for (final row in c.rows) row.id]);
    expect(api.batches.single.version, bulkTarget);
    expect(api.batches.single.disconnect, isTrue);
    expect(api.calls, isEmpty, reason: 'no request per desktop');
    expect(pauses, isEmpty, reason: 'nothing waits its turn');
    expect(api.tokensMatched, isTrue);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.acknowledged), isTrue);
    expect(c.rows.first.message, '서버 접수됨 · 설치 결과를 기다려요');
    expect(c.requestedCount, 22);
    // While the request was out nothing could be stopped and no desktop was
    // waiting for a turn; afterwards nothing is left to send.
    expect(states.where((state) => state.$1), isNotEmpty);
    expect(states.any((state) => state.$2), isFalse);
    expect(states.every((state) => state.$3 == 0), isTrue);
    expect((c.submitting, c.batching, c.stoppable, c.pendingCount), (false, false, false, 0));
    c.dispose();
  });

  test('Closing after the request stops nothing: every desktop goes on to its result', () async {
    final api = FakeBatchApi();
    final machines = batchMachines(5);
    final c = pacedController(api, machines, []);
    c.selectAll(true);
    await c.submitSelected();
    // What the window's close does.
    c.stopPending();
    expect(c.rows.every((row) => row.phase == BulkHostPhase.acknowledged), isTrue);
    expect(c.rows.any((row) => row.phase == BulkHostPhase.stopped), isFalse);
    expect(c.hasServerWork, isTrue);
    // The server's observations still move every row, all in the same read.
    c.synchronize([
      for (final machine in machines)
        bulkMachine(
          machine.id,
          state: bulkState(
            batch: true,
            available: false,
            operation: HostUpdateOperation(
              status: 'downloading',
              targetVersion: bulkTarget,
              progress: 40,
              checkedAt: DateTime.utc(2026, 10, 27, 10, 1),
            ),
          ),
        ),
    ]);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.downloading), isTrue);
    expect(c.rows.first.message, '설치 파일 다운로드 40%');
    c.synchronize([
      for (final machine in machines)
        bulkMachine(
          machine.id,
          state: bulkState(
            batch: true,
            version: bulkTarget,
            newer: false,
            available: false,
            operation: HostUpdateOperation(
              status: 'completed',
              targetVersion: bulkTarget,
              checkedAt: DateTime.utc(2026, 10, 27, 10, 2),
            ),
          ),
        ),
    ]);
    expect(c.completedCount, 5);
    expect(c.finished, isTrue);
    expect(api.batches.length, 1);
    c.dispose();
  });

  test('Each desktop has its own answer: a refusal is that row\'s result and the others start', () async {
    final api = FakeBatchApi()
      ..refusals['pve-200'] = const HostUpdateBatchResult.refused('host_offline')
      ..refusals['pve-201'] = const HostUpdateBatchResult.refused('host_update_current')
      ..refusals['pve-202'] = const HostUpdateBatchResult.refused('desktop_not_found')
      ..batchHandler = null;
    final answered = api.requestHostUpdates;
    // pve-203 is missing from the answer: nothing is known about its request.
    api.batchHandler = (call, _) async {
      api.batchHandler = null;
      api.batches.removeLast();
      final answers = await answered(
        'in-memory-token',
        call.ids,
        call.version,
        disconnectSessions: call.disconnect,
      );
      return answers..remove('pve-203');
    };
    final c = pacedController(api, batchMachines(6), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches.length, 1);
    expect([for (final row in c.rows) row.phase], [
      BulkHostPhase.failed,
      BulkHostPhase.failed,
      BulkHostPhase.failed,
      BulkHostPhase.uncertain,
      BulkHostPhase.acknowledged,
      BulkHostPhase.acknowledged,
    ]);
    expect(c.rows[0].message, 'Host가 오프라인이라 요청을 접수하지 못했어요');
    expect(c.rows[1].message, '서버에서 이미 최신 버전임을 확인했어요');
    expect(c.rows[2].message, '서버에서 요청을 접수하지 못했어요. 창을 닫고 다시 시도하세요.');
    expect(c.rows[3].message, '요청·설치 결과 확인 필요 · 자동으로 다시 요청하지 않아요');
    // A row with a result is not asked again by a second press.
    c.selectAll(true);
    expect(c.selectedCount, 0);
    expect((c.catalogChanged, c.authorizationStopped, c.stopped), (false, false, false));
    c.dispose();
  });

  test('Desktops another account is connected to wait for it in the same request: nothing is asked twice', () async {
    final api = FakeBatchApi()
      ..batchHandler = (call, index) async => {
        for (final id in call.ids)
          id: id == 'pve-200' || id == 'pve-202'
              ? HostUpdateBatchResult.started(
                  bulkState(
                    batch: true,
                    sessionActive: true,
                    operation: bulkOperation('waiting', code: 'session_active'),
                  ),
                  waitsForOtherUser: true,
                )
              : HostUpdateBatchResult.started(
                  bulkState(batch: true, operation: bulkOperation('accepted')),
                ),
      };
    final pauses = <Duration>[];
    final c = pacedController(api, batchMachines(4), pauses);
    c.selectAll(true);
    await c.submitSelected();
    expect(
      [for (final call in api.batches) (call.ids.join(' '), call.disconnect)],
      [('pve-200 pve-201 pve-202 pve-203', true)],
    );
    expect(pauses, isEmpty);
    expect([for (final row in c.rows) row.phase], [
      BulkHostPhase.waiting,
      BulkHostPhase.acknowledged,
      BulkHostPhase.waiting,
      BulkHostPhase.acknowledged,
    ]);
    expect([for (final row in c.rows) row.otherUser], [true, false, true, false]);
    expect(c.rows[0].message, '다른 사용자 연결이 끝나면 업데이트');
    c.dispose();

    // desktop_busy is a row's result like any other refusal; nothing is sent again.
    final busy = FakeBatchApi()
      ..refusals['pve-200'] = const HostUpdateBatchResult.refused('desktop_busy', 'other_user');
    final other = pacedController(busy, batchMachines(2), []);
    other.selectAll(true);
    await other.submitSelected();
    expect(busy.batches.length, 1);
    expect(other.rows.first.phase, BulkHostPhase.failed);
    expect(other.rows.last.phase, BulkHostPhase.acknowledged);
    other.dispose();
  });

  test('A limiter refusal of the whole request is repeated a bounded number of times, and can be stopped', () async {
    BrokerException limited() =>
        const BrokerException('too_many_host_update_attempts', 429);
    // Refused once, then taken.
    var api = FakeBatchApi();
    api.batchHandler = (call, index) async {
      if (index == 0) throw limited();
      return {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(batch: true, operation: bulkOperation('accepted')),
          ),
      };
    };
    var pauses = <Duration>[];
    var c = pacedController(api, batchMachines(3), pauses);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches.length, 2);
    expect(pauses, [const Duration(seconds: 60)]);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.acknowledged), isTrue);
    c.dispose();

    // Refused every time: three requests in all, then each row says why.
    api = FakeBatchApi()..batchHandler = (_, _) async => throw limited();
    pauses = <Duration>[];
    c = pacedController(api, batchMachines(3), pauses);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches.length, 3);
    expect(pauses.length, 2);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.failed), isTrue);
    expect(c.rows.first.message, '요청이 많아 접수되지 않았어요. 잠시 후 다시 시도하세요.');
    // Known not to have been taken: the rows can be chosen again.
    expect(c.rows.every((row) => row.eligible), isTrue);
    c.dispose();

    // Stopped during the wait: no further request, rows end as stopped.
    api = FakeBatchApi()..batchHandler = (_, _) async => throw limited();
    final hold = Completer<void>();
    c = pacedController(api, batchMachines(3), [], hold: hold);
    c.selectAll(true);
    final pending = c.submitSelected();
    for (var i = 0; i < 20 && !c.pacing; i++) {
      await bulkTick();
    }
    expect(c.pacing, isTrue);
    expect(c.stoppable, isTrue, reason: 'a held-back batch can be stopped');
    expect(c.rows.first.phase, BulkHostPhase.rateLimited);
    expect(c.pendingCount, 3);
    c.stopPending();
    await pending;
    hold.complete();
    await bulkTick();
    expect(api.batches.length, 1);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.stopped), isTrue);
    expect(c.rows.every((row) => row.eligible), isTrue);
    c.dispose();
  });

  test('No answer in time: every row is uncertain and nothing is sent again', () async {
    final late = Completer<Map<String, HostUpdateBatchResult>>();
    final api = FakeBatchApi()..batchHandler = (_, _) => late.future;
    final c = pacedController(
      api,
      batchMachines(3),
      [],
      timeout: const Duration(milliseconds: 20),
    );
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches.length, 1);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.uncertain), isTrue);
    expect(c.canSubmit, isFalse, reason: 'the request may still arrive');
    c.selectAll(true);
    expect(c.selectedCount, 0);
    // Its late answer changes nothing by itself; the server's list does.
    late.complete({});
    await bulkTick();
    expect(c.rows.every((row) => row.phase == BulkHostPhase.uncertain), isTrue);
    expect(c.canSubmit, isTrue);
    c.dispose();

    // A broken line is the same: unknown, never repeated.
    final broken = FakeBatchApi()
      ..batchHandler = (_, _) async => throw const BrokerException('network_error');
    final other = pacedController(broken, batchMachines(2), []);
    other.selectAll(true);
    await other.submitSelected();
    expect(broken.batches.length, 1);
    expect(other.rows.every((row) => row.phase == BulkHostPhase.uncertain), isTrue);
    other.dispose();
  });

  test('An ended sign-in stops the run, whether the whole request or one desktop says so', () async {
    final whole = FakeBatchApi()
      ..batchHandler = (_, _) async =>
          throw const BrokerException('session_expired', 401);
    var c = pacedController(whole, batchMachines(3), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(c.authorizationStopped, isTrue);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.failed), isTrue);
    expect(c.rows.first.message, '업데이트 권한이 없거나 로그인이 만료됐어요');
    expect(c.canSubmit, isFalse);
    c.dispose();

    final part = FakeBatchApi()
      ..refusals['pve-201'] = const HostUpdateBatchResult.refused('session_expired')
      ..refusals['pve-202'] = const HostUpdateBatchResult.refused('session_expired');
    c = pacedController(part, batchMachines(3), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(c.authorizationStopped, isTrue);
    expect([for (final row in c.rows) row.phase], [
      BulkHostPhase.acknowledged,
      BulkHostPhase.failed,
      BulkHostPhase.failed,
    ]);
    expect(c.rows.last.message, '업데이트 권한이 없거나 로그인이 만료됐어요');
    expect(part.batches.length, 1);
    c.dispose();
  });

  test('A changed latest release stops the run and is never retargeted', () async {
    final api = FakeBatchApi()
      ..refusals['pve-200'] = const HostUpdateBatchResult.refused('host_release_unavailable');
    var c = pacedController(api, batchMachines(3), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(c.catalogChanged, isTrue);
    expect(api.batches.length, 1);
    expect([for (final row in c.rows) row.phase], [
      BulkHostPhase.failed,
      BulkHostPhase.acknowledged,
      BulkHostPhase.acknowledged,
    ]);
    expect(c.rows.first.message, '최신 배포가 바뀌었어요. 창을 닫고 다시 확인하세요.');
    expect(c.canSubmit, isFalse);
    c.dispose();

    // The answer of a started desktop names another latest release.
    final moved = FakeBatchApi()
      ..batchHandler = (call, _) async => {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(
              batch: true,
              latest: '0.2.82',
              operation: bulkOperation('accepted'),
            ),
          ),
      };
    c = pacedController(moved, batchMachines(2), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(c.catalogChanged, isTrue);
    expect(moved.batches.single.version, bulkTarget);
    c.dispose();
  });

  test('More desktops than one request may name go in parts, still without a wait', () async {
    final api = FakeBatchApi(), pauses = <Duration>[];
    final c = pacedController(api, batchMachines(600), pauses);
    c.selectAll(true);
    await c.submitSelected();
    expect([for (final call in api.batches) call.ids.length], [256, 256, 88]);
    expect(
      {for (final call in api.batches) ...call.ids}.length,
      600,
      reason: 'every desktop once',
    );
    expect(pauses, isEmpty);
    expect(c.rows.every((row) => row.phase == BulkHostPhase.acknowledged), isTrue);
    c.dispose();

    // While a later part has not left, closing would stop it: the window
    // offers to stop, and says closing is fine only after the last answer.
    final seen = <bool>[];
    late final BulkHostUpdateController parts;
    final held = FakeBatchApi();
    held.batchHandler = (call, index) async {
      seen.add(parts.stoppable);
      if (index == 1) parts.stopPending();
      return {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(batch: true, operation: bulkOperation('accepted')),
          ),
      };
    };
    parts = pacedController(held, batchMachines(600), []);
    parts.selectAll(true);
    await parts.submitSelected();
    expect(seen, [true, true], reason: 'two parts left, then one');
    expect([for (final call in held.batches) call.ids.length], [256, 256]);
    expect(parts.stoppable, isFalse);
    expect(
      [for (final phase in BulkHostPhase.values) parts.rows.where((row) => row.phase == phase).length]
          .where((count) => count > 0)
          .toList(),
      [512, 88],
    );
    expect(parts.rows.skip(512).every((row) => row.phase == BulkHostPhase.stopped), isTrue);
    expect(parts.rows.skip(512).every((row) => row.eligible), isTrue);
    parts.dispose();

    // The last part: nothing left that closing could stop.
    final last = <bool>[];
    late final BulkHostUpdateController whole;
    final one = FakeBatchApi();
    one.batchHandler = (call, index) async {
      last.add(whole.stoppable);
      return {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(batch: true, operation: bulkOperation('accepted')),
          ),
      };
    };
    whole = pacedController(one, batchMachines(300), []);
    whole.selectAll(true);
    await whole.submitSelected();
    expect(last, [true, false]);
    whole.dispose();
  });

  test('Closed while the request is out: the one request named every desktop, and nothing else was to be sent', () async {
    final api = FakeBatchApi();
    final answer = Completer<void>();
    api.batchHandler = (call, _) async {
      await answer.future;
      return {
        for (final id in call.ids)
          id: id == 'pve-201'
              ? HostUpdateBatchResult.started(
                  bulkState(
                    batch: true,
                    sessionActive: true,
                    operation: bulkOperation('waiting', code: 'session_active'),
                  ),
                  waitsForOtherUser: true,
                )
              : HostUpdateBatchResult.started(
                  bulkState(batch: true, operation: bulkOperation('accepted')),
                ),
      };
    };
    final c = pacedController(api, batchMachines(3), []);
    c.selectAll(true);
    final pending = c.submitSelected();
    await bulkTick();
    expect(api.batches.single.ids, ['pve-200', 'pve-201', 'pve-202']);
    expect(c.stoppable, isFalse);
    // What the window's close does.
    c.stopPending();
    c.dispose();
    answer.complete();
    await pending;
    expect(api.batches.length, 1, reason: 'the desktop that waits for another account needs no second request');
    expect([for (final row in c.rows) row.phase], [
      BulkHostPhase.acknowledged,
      BulkHostPhase.waiting,
      BulkHostPhase.acknowledged,
    ]);
  });

  test('A request the limiter held back looks at its desktops again before it is sent', () async {
    final api = FakeBatchApi();
    api.batchHandler = (call, index) async {
      if (index == 0) throw const BrokerException('too_many_host_update_attempts', 429);
      return {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(batch: true, operation: bulkOperation('accepted')),
          ),
      };
    };
    final hold = Completer<void>();
    final machines = batchMachines(3);
    final c = pacedController(api, machines, [], hold: hold);
    c.selectAll(true);
    final pending = c.submitSelected();
    for (var i = 0; i < 20 && !c.pacing; i++) {
      await bulkTick();
    }
    expect(c.pacing, isTrue);
    // During the wait one Host was updated another way.
    c.synchronize([
      machines[0],
      bulkMachine(
        machines[1].id,
        state: bulkState(batch: true, version: bulkTarget, newer: false, available: false),
      ),
      machines[2],
    ]);
    hold.complete();
    await pending;
    expect([for (final call in api.batches) call.ids.join(' ')], [
      'pve-200 pve-201 pve-202',
      'pve-200 pve-202',
    ]);
    expect(c.rows[1].phase, BulkHostPhase.unavailable);
    expect(c.rows[0].phase, BulkHostPhase.acknowledged);
    expect(c.rows[2].phase, BulkHostPhase.acknowledged);
    c.dispose();
  });

  test('A broker without the batch request gets one request per desktop, as before', () async {
    // The list does not name the protocol.
    var api = FakeBatchApi();
    var pauses = <Duration>[];
    var c = pacedController(api, batchMachines(3, batch: false), pauses);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches, isEmpty);
    expect([for (final call in api.calls) call.id], ['pve-200', 'pve-201', 'pve-202']);
    expect(pauses, [
      const Duration(milliseconds: 3100),
      const Duration(milliseconds: 3100),
    ]);
    expect(api.maxActive, 1);
    c.dispose();

    // One desktop of the list without it: the whole run goes the old way.
    api = FakeBatchApi();
    c = pacedController(api, [
      ...batchMachines(2),
      bulkMachine('pve-300', state: bulkState()),
    ], []);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches, isEmpty);
    expect(api.calls.length, 3);
    c.dispose();

    // The object before the API cannot send it.
    api = FakeBatchApi()..hostUpdateBatch = false;
    c = pacedController(api, batchMachines(3), []);
    c.selectAll(true);
    await c.submitSelected();
    expect(api.batches, isEmpty);
    expect(api.calls.length, 3);
    c.dispose();

    // An API that never had it.
    final plain = FakeBulkApi();
    final old = bulkController(plain, batchMachines(3));
    old.selectAll(true);
    await old.submitSelected();
    expect(plain.calls.length, 3);
    old.dispose();
  });

  test('A desktop that stopped being eligible before the press is left out of the request', () async {
    final api = FakeBatchApi();
    final machines = batchMachines(3);
    final c = pacedController(api, machines, []);
    c.selectAll(true);
    // Its Host went offline after it was chosen.
    c.synchronize([
      machines[0],
      bulkMachine(
        machines[1].id,
        state: bulkState(batch: true, connected: false, available: false),
      ),
      machines[2],
    ]);
    await c.submitSelected();
    expect(api.batches.single.ids, ['pve-200', 'pve-202']);
    expect(c.rows[1].phase, BulkHostPhase.unavailable);
    expect(c.rows[1].message, 'Host 오프라인');
    c.dispose();
  });

  testWidgets('The window: one press starts every desktop, and it says closing is fine', (tester) async {
    final api = FakeBatchApi();
    final answer = Completer<void>();
    api.batchHandler = (call, _) async {
      await answer.future;
      return {
        for (final id in call.ids)
          id: HostUpdateBatchResult.started(
            bulkState(batch: true, operation: bulkOperation('accepted')),
          ),
      };
    };
    final machines = ValueNotifier(batchMachines(4));
    await openBulk(tester, api, machines);
    await tester.tap(find.byKey(const Key('bulk-host-select-all')));
    await tester.pump();
    expect(find.text('선택한 4대 업데이트'), findsOneWidget);
    await tester.tap(find.byKey(const Key('bulk-host-submit')));
    await tester.pump();
    // The request is out: all four rows at once, nothing waiting a turn, and
    // nothing to stop (the close button is the plain one).
    expect(api.batches.single.ids.length, 4);
    expect(find.text('서버에 요청하는 중…'), findsNWidgets(4));
    expect(find.byKey(const Key('bulk-host-queue-wait')), findsNothing);
    expect(find.byKey(const Key('bulk-host-stop')), findsNothing);
    expect(find.text('남은 요청 중지·닫기'), findsNothing);
    expect(find.widgetWithText(TextButton, '닫기'), findsOneWidget);
    // Until the broker has answered, the window does not yet say that
    // closing is fine (a refusal by the limiter would start nothing).
    expect(find.text('창을 닫아도 설치는 계속돼요.\n다시 열면 진행 상태가 보여요.'), findsNothing);
    expect(find.text('서버 접수는 설치 완료가 아니에요.\n각 데스크톱의 결과를 확인하세요.'), findsOneWidget);
    answer.complete();
    await tester.pump();
    await tester.pump();
    expect(find.text('서버 접수됨 · 설치 결과를 기다려요'), findsNWidgets(4));
    expect(find.byKey(const Key('bulk-host-continues')), findsOneWidget);
    expect(find.text('창을 닫아도 설치는 계속돼요.\n다시 열면 진행 상태가 보여요.'), findsOneWidget);
    expect(find.text('서버 접수는 설치 완료가 아니에요.\n각 데스크톱의 결과를 확인하세요.'), findsNothing);
    expect(find.text('진행 중 4대 · 완료 0대 · 실패 0대'), findsOneWidget);
    // Closed right away: no further request, none taken back.
    await tester.tap(find.byKey(const Key('bulk-host-close')));
    for (var i = 0; i < 10; i++) {
      await tester.pump(const Duration(milliseconds: 50));
    }
    expect(find.byKey(const Key('bulk-host-update-dialog')), findsNothing);
    expect(api.batches.length, 1);
    expect(api.calls, isEmpty);

    // Opened again while they install: each row shows where it is.
    machines.value = [
      for (final machine in machines.value)
        bulkMachine(
          machine.id,
          state: bulkState(
            batch: true,
            available: false,
            operation: HostUpdateOperation(
              status: 'installing',
              targetVersion: bulkTarget,
              checkedAt: DateTime.utc(2026, 10, 27, 10, 2),
            ),
          ),
        ),
    ];
    await tester.tap(find.byKey(const Key('open-bulk')));
    await tester.pump();
    await tester.pump();
    expect(find.text('Host 설치 중'), findsNWidgets(4));
    expect(api.batches.length, 1);
  });

  testWidgets('The window lists the desktops that can be updated first, and no row moves while they run', (tester) async {
    final api = FakeBatchApi();
    final machines = ValueNotifier([
      bulkMachine('pve-1', state: bulkState(batch: true, connected: false, available: false)),
      bulkMachine('pve-2', state: bulkState(batch: true)),
      bulkMachine('pve-3', state: bulkState(batch: true, version: bulkTarget, newer: false, available: false)),
      bulkMachine('pve-4', state: bulkState(batch: true)),
      // Already being updated when the window opens.
      bulkMachine(
        'pve-5',
        state: bulkState(
          batch: true,
          available: false,
          operation: bulkOperation('downloading'),
        ),
      ),
    ]);
    await openBulk(tester, api, machines, size: const Size(960, 1400), settle: false);
    List<String> order() {
      final rows = [
        for (var id = 1; id <= 5; id++)
          (
            'pve-$id',
            tester.getTopLeft(find.byKey(ValueKey('bulk-host-select-pve-$id'))).dy,
          ),
      ]..sort((a, b) => a.$2.compareTo(b.$2));
      return [for (final row in rows) row.$1];
    }

    expect(order(), ['pve-2', 'pve-4', 'pve-5', 'pve-1', 'pve-3']);
    await tester.tap(find.byKey(const Key('bulk-host-select-all')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('bulk-host-submit')));
    await tester.pump();
    await tester.pump();
    expect(api.batches.single.ids, ['pve-2', 'pve-4']);
    // One finishes, one goes offline for its install, the offline one comes
    // back: every row stays where it was.
    machines.value = [
      bulkMachine('pve-1', state: bulkState(batch: true)),
      bulkMachine(
        'pve-2',
        state: bulkState(
          batch: true,
          version: bulkTarget,
          newer: false,
          available: false,
          operation: HostUpdateOperation(
            status: 'completed',
            targetVersion: bulkTarget,
            checkedAt: DateTime.utc(2026, 10, 27, 10, 3),
          ),
        ),
      ),
      bulkMachine('pve-3', state: bulkState(batch: true, version: bulkTarget, newer: false, available: false)),
      bulkMachine(
        'pve-4',
        state: bulkState(
          batch: true,
          connected: false,
          available: false,
          operation: HostUpdateOperation(
            status: 'installing',
            targetVersion: bulkTarget,
            checkedAt: DateTime.utc(2026, 10, 27, 10, 3),
          ),
        ),
      ),
      bulkMachine('pve-5', state: bulkState(batch: true, available: false, operation: bulkOperation('downloading'))),
    ];
    await tester.pump();
    await tester.pump();
    expect(order(), ['pve-2', 'pve-4', 'pve-5', 'pve-1', 'pve-3']);
    expect(tester.takeException(), isNull);
  });

  testWidgets('The window with a broker without the batch request still says what closing stops', (tester) async {
    final api = FakeBatchApi();
    final first = Completer<void>();
    api.handler = (call, index) async {
      if (index == 0) await first.future;
      return bulkState(operation: bulkOperation('accepted'));
    };
    final machines = ValueNotifier(batchMachines(3, batch: false));
    await openBulk(tester, api, machines);
    await tester.tap(find.byKey(const Key('bulk-host-select-all')));
    await tester.pump();
    await tester.tap(find.byKey(const Key('bulk-host-submit')));
    await tester.pump();
    expect(api.calls.length, 1);
    expect(find.byKey(const Key('bulk-host-queue-wait')), findsOneWidget);
    expect(find.byKey(const Key('bulk-host-stop')), findsOneWidget);
    expect(find.text('남은 요청 중지·닫기'), findsOneWidget);
    expect(find.text('창을 닫아도 설치는 계속돼요.\n다시 열면 진행 상태가 보여요.'), findsNothing);
    expect(find.text('서버 접수는 설치 완료가 아니에요.\n각 데스크톱의 결과를 확인하세요.'), findsOneWidget);
    first.complete();
    // Rows at work keep a moving bar: nothing settles while they install.
    for (var i = 0; i < 6; i++) {
      await tester.pump(const Duration(milliseconds: 50));
    }
    expect(api.calls.length, 3);
    // Every request has left: closing stops nothing now, and it says so.
    expect(find.byKey(const Key('bulk-host-stop')), findsNothing);
    expect(find.text('창을 닫아도 설치는 계속돼요.\n다시 열면 진행 상태가 보여요.'), findsOneWidget);
  });
}
