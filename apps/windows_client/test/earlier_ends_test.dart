import 'dart:io';

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/client_diagnostic_codes.dart';
import 'package:multitap_client/data/client_diagnostics.dart';
import 'package:multitap_client/data/earlier_ends.dart';
import 'package:multitap_client/data/product_log.dart';

/// earlier-ends-v1: what the runner read of earlier runs becomes appStarted
/// records, told once.
void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  const channel = MethodChannel('multitap/window');
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  final now = DateTime.fromMillisecondsSinceEpoch(1797600000000);
  final calls = <MethodCall>[];
  late ProductLog log;

  void answer(List<Object?> answers) {
    calls.clear();
    var index = 0;
    messenger.setMockMethodCallHandler(channel, (call) async {
      calls.add(call);
      if (call.method != 'earlierEnds') return null;
      final value = answers[index.clamp(0, answers.length - 1)];
      index++;
      return value;
    });
  }

  EarlierEnds ends({int polls = 5}) => EarlierEnds(
    log: log,
    now: () => now,
    poll: Duration.zero,
    polls: polls,
  );
  Map<String, Object?> crash(int agoMs, {int code = 0xc0000005}) => {
    'kind': 1,
    'at': now.millisecondsSinceEpoch - agoMs,
    'version': 1001066,
    'code': code,
    'module': 8,
    'moduleHash': 0xdeadbeef,
    'moduleStamp': 0x65c2f0aa,
    'offset': 0x4d79a,
  };

  setUp(() => log = ProductLog());
  tearDown(() {
    messenger.setMockMethodCallHandler(channel, null);
    log.dispose();
  });

  test('A crash and a hang are told oldest first with their numbers, then marked as reported', () async {
    answer([
      null, // still reading
      {
        'lost': null,
        'ends': [
          crash(60000),
          {'kind': 2, 'at': now.millisecondsSinceEpoch - 90000, 'version': 1001068, 'code': 0, 'module': 0, 'moduleHash': 0, 'moduleStamp': 0, 'offset': 0},
        ],
      },
    ]);
    await ends().report(delivered: () async => true);
    expect(log.entries.map((e) => (e.event, e.code)), [
      (LogEvent.appStarted, 'app_hung'),
      (LogEvent.appStarted, 'app_crashed'),
    ]);
    expect(log.entries.first.values, {'ok': false, 'endAgoMs': 90000, 'endVersion': 1001068});
    expect(log.entries.last.values, {
      'ok': false,
      'endAgoMs': 60000,
      'endVersion': 1001066,
      'endCode': 0xc0000005,
      'endModule': 8,
      'endModuleHash': 0xdeadbeef,
      'endModuleStamp': 0x65c2f0aa,
      'endOffset': 0x4d79a,
    });
    expect(calls.map((call) => call.method), ['earlierEnds', 'earlierEnds', 'earlierEndsReported']);
    expect(calls.last.arguments, now.millisecondsSinceEpoch - 60000);
  });

  test('Records that did not reach the server are not marked, so the next start tells them', () async {
    answer([
      {'lost': null, 'ends': [crash(1000)]},
    ]);
    await ends().report(delivered: () async => false);
    expect(log.entries, hasLength(1));
    expect(calls.map((call) => call.method), ['earlierEnds']);
  });

  test('A run that vanished with nothing recorded by Windows is one ended from outside', () async {
    final started = now.millisecondsSinceEpoch - 5000;
    answer([
      {'lost': started, 'ends': <Object?>[]},
    ]);
    await ends().report(delivered: () async => true);
    expect(log.entries.single.code, 'app_ended');
    expect(log.entries.single.values, {'ok': false, 'endAgoMs': 5000});
    expect(calls.map((call) => call.method), ['earlierEnds'], reason: 'There is no Windows event to mark.');
  });

  test('The crash of that run explains it; an older one does not', () async {
    final started = now.millisecondsSinceEpoch - 600000;
    answer([
      {'lost': started, 'ends': [crash(60000)]},
    ]);
    await ends().report(delivered: () async => true);
    expect(log.entries.map((e) => e.code), ['app_crashed']);
    answer([
      {'lost': started, 'ends': [crash(86400000)]},
    ]);
    await ends().report(delivered: () async => true);
    expect(log.entries.skip(1).map((e) => e.code), ['app_crashed', 'app_ended']);
  });

  test('Android: the reason of each end with its numbers, and the newest of them marked', () async {
    const android = MethodChannel('multitap/android/earlier-ends');
    final asked = <MethodCall>[];
    messenger.setMockMethodCallHandler(android, (call) async {
      asked.add(call);
      if (call.method != 'earlierEnds') return null;
      final at = now.millisecondsSinceEpoch;
      return {
        'lost': null,
        'ends': [
          {'kind': 3, 'at': at - 1000, 'reason': 3, 'status': 0, 'importance': 125, 'streaming': true, 'version': 1001051},
          {'kind': 1, 'at': at - 5000, 'reason': 4, 'status': 0, 'importance': 100, 'streaming': false, 'version': 1001051, 'type': 0xfedcba98, 'place': 0x12345678, 'line': 412},
        ],
      };
    });
    addTearDown(() => messenger.setMockMethodCallHandler(android, null));
    await EarlierEnds(channel: android, log: log, now: () => now, poll: Duration.zero).report(delivered: () async => true);
    expect(log.entries.map((e) => e.code), ['app_crashed', 'app_ended']);
    expect(log.entries.first.values, {
      'ok': false,
      'endAgoMs': 5000,
      'endVersion': 1001051,
      'endReason': 4,
      'endStatus': 0,
      'endImportance': 100,
      'endStreaming': false,
      'endTypeHash': 0xfedcba98,
      'endPlaceHash': 0x12345678,
      'endLine': 412,
    });
    expect(log.entries.last.values, {
      'ok': false,
      'endAgoMs': 1000,
      'endVersion': 1001051,
      'endReason': 3,
      'endStatus': 0,
      'endImportance': 125,
      'endStreaming': true,
    });
    expect(asked.map((call) => call.method), ['earlierEnds', 'earlierEndsReported']);
    expect(asked.last.arguments, now.millisecondsSinceEpoch - 1000);
  });

  test('Nothing to tell records nothing and sends nothing', () async {
    answer([
      {'lost': null, 'ends': <Object?>[]},
    ]);
    var asked = 0;
    await ends().report(delivered: () async {
      asked++;
      return true;
    });
    expect(log.entries, isEmpty);
    expect(asked, 0);
  });

  test('It is told once per run, and an answer that never comes ends the questions', () async {
    answer([
      {'lost': 1, 'ends': <Object?>[]},
    ]);
    final once = ends();
    await once.report(delivered: () async => true);
    await once.report(delivered: () async => true);
    expect(log.entries, hasLength(1));
    answer([null]);
    await ends(polls: 4).report(delivered: () async => true);
    expect(calls, hasLength(4));
    expect(log.entries, hasLength(1));
  });

  test('Malformed answers, a refusal and a runner without it are nothing', () async {
    answer([
      {
        'lost': 'yes',
        'ends': [
          null,
          {'kind': 0, 'at': 1},
          {'kind': 4, 'at': 1},
          {'kind': 3, 'at': 0},
          {'kind': 1, 'at': 'x'},
          {'kind': 1, 'at': 0},
        ],
      },
    ]);
    await ends().report(delivered: () async => true);
    messenger.setMockMethodCallHandler(channel, (_) async => throw PlatformException(code: 'earlier_ends_unavailable'));
    await ends().report(delivered: () async => true);
    messenger.setMockMethodCallHandler(channel, null);
    await ends().report(delivered: () async => true);
    expect(log.entries, isEmpty);
  });

  test('The broker keeps every field and code, and the reporter sends them', () async {
    final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
    for (final code in ['app_crashed', 'app_hung', 'app_ended']) {
      expect(diagnosticCodes, contains(code));
      expect(server, contains("'$code'"));
    }
    const fields = ['endAgoMs', 'endVersion', 'endCode', 'endModule', 'endModuleHash', 'endModuleStamp', 'endOffset',
      'endReason', 'endStatus', 'endImportance', 'endStreaming', 'endTypeHash', 'endPlaceHash', 'endLine'];
    for (final field in fields) {
      expect(logFields, contains(field));
      expect(server, contains("'$field'"));
    }
    final sent = <Map<String, Object?>>[];
    final reporter = ClientDiagnostics(
      log: log,
      version: () => '1.1.72+327',
      interval: const Duration(days: 1),
      send: (report) async {
        sent.add(report);
        return DiagnosticDelivery.accepted;
      },
    );
    answer([
      {'lost': null, 'ends': [crash(1000)]},
    ]);
    await ends().report(delivered: () async {
      await reporter.flush();
      return !reporter.pending;
    });
    final rows = (sent.single['events']! as List).cast<Map<String, Object?>>();
    expect(rows.last['event'], 'appStarted');
    expect(rows.last['code'], 'app_crashed');
    expect((rows.last['values']! as Map)['endOffset'], 0x4d79a);
    expect(rows.last.containsKey('desktopId'), isFalse);
    expect(calls.last.method, 'earlierEndsReported');
    reporter.close();
  });
}
