import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/client_diagnostics.dart';
import 'package:multitap_client/data/stream_stall.dart';

// [kind, serial, gapMs, agoMs, key, queue, queueMax, offers, full, decodes,
//  decodeMaxUs, pending, skipped, waitMs], as RemoteEngine::Stats reports it.
List<int> record(int serial, {int gapMs = 1000, int agoMs = 0, int kind = 1}) => [
  kind, serial, gapMs, agoMs, 1, 8, 8, 3, 5, 2, 18000, 1, 0, 0,
];

void main() {
  test('A gap names the part of its work the picture thread spent it in', () {
    final watch = StallWatch(hostCoverUs: 0, spacingUs: 0);
    // Full queue, one decode, the thread waiting 900 ms for the GPU with 12 ms of processor time.
    watch.engine([
      [...record(1), 16, 3, 900, 12],
      // Kind 2 (Flutter's take) has no part; neither has an earlier engine's record.
      [...record(1, kind: 2), 0, 0, 0, 0],
      [...record(2), 16],
      // Another length is not a record.
      [...record(3), 16, 3],
    ], null, 5000000);
    final events = watch.take(5000000) + watch.take(9000000);
    expect(events, hasLength(3));
    final part = events.firstWhere((e) => e['stallKind'] == 1 && e.containsKey('stallPart'));
    expect([part['stallPart'], part['stallPartMs'], part['stallCpuMs'], part['stallPtsGapMs']], [3, 900, 12, 16]);
    expect(events.where((e) => e.containsKey('stallPart')), hasLength(1));
    expect(part.keys.every(streamStallFields.contains), isTrue);
  });

  test('A stall becomes one event once the Host window covering it arrived', () {
    final watch = StallWatch();
    // Arrivals every 16 ms, then nothing for 900 ms.
    for (var us = 0; us <= 1000000; us += 16000) {
      watch.arrival(us);
    }
    watch.arrival(1900000);
    watch.host({
      'stall': {'encodeGapMs': 17, 'keyFrames': 0},
      'udpBacklogKeys': 3, 'udpClientKeys': 1, 'udpRefused': 0,
    }, 900000);
    watch.engine(null, {'udpGaps': 10, 'udpKeyRequests': 1, 'udpQueueSkips': 0}, 900000);
    // The engine published again at 2.0 s after a 1 s gap.
    watch.engine([record(1, agoMs: 0)], {'udpGaps': 14, 'udpKeyRequests': 3, 'udpQueueSkips': 1}, 2000000);
    expect(watch.take(2000000), isEmpty, reason: 'waits for the Host window');
    watch.host({
      'stall': {'encodeGapMs': 40, 'captureGapMs': 35, 'encodeMs': 9, 'keyFrames': 1, 'keyRequests': 1, 'bitrateSteps': 1, 'targetMinKbps': 18000},
      'udpBacklogKeys': 3, 'udpClientKeys': 2, 'udpRefused': 0,
    }, 1900000);
    watch.host({
      'stall': {'encodeGapMs': 20, 'keyFrames': 1, 'keyRequests': 1, 'targetMinKbps': 20000},
      'udpBacklogKeys': 3, 'udpClientKeys': 3, 'udpRefused': 2,
    }, 2900000);
    final events = watch.take(3300000, rttMs: 9, decoderBusy: 274, udpActivePath: 1);
    expect(events, hasLength(1));
    final event = events.single;
    expect(event['stallKind'], 1);
    expect(event['stallMs'], 1000);
    expect(event['stallFull'], 5);
    expect(event['stallDecodeMaxUs'], 18000);
    expect(event['stallArrivalMs'], 908);
    expect(event['stallUdpLost'], 4);
    expect(event['stallUdpKeys'], 2);
    expect(event['stallUdpSkips'], 1);
    // Windows that ended at 1.9 s and 2.9 s cover a stall from 1.0 to 2.0 s.
    expect(event['hostWindows'], 2);
    expect(event['hostEncodeGapMs'], 40);
    expect(event['hostCaptureGapMs'], 35);
    expect(event['hostKeyFrames'], 2);
    expect(event['hostKeyRequests'], 2);
    expect(event['hostTargetMinKbps'], 18000);
    expect(event['hostUdpClientKeys'], 2);
    expect(event['hostUdpRefused'], 2);
    expect(event['rttMs'], 9);
    expect(event['decoderBusy'], 274);
    expect(event['udpActivePath'], 1);
    expect(event['stallDropped'], 0);
    expect(event.keys.every(streamStallFields.contains), isTrue);
    expect(watch.takeWindow(), (1, 1000));
    expect(watch.takeWindow(), (0, 0));
  });

  test('A record is reported once; a restarted engine counts again', () {
    final watch = StallWatch(hostCoverUs: 0, spacingUs: 0, minuteRows: 100);
    watch.engine([record(1)], null, 1000000);
    watch.engine([record(1, agoMs: 1000), record(2)], null, 2000000);
    expect(watch.take(2000000), hasLength(2));
    watch.engine([record(1, agoMs: 2000), record(2, agoMs: 1000)], null, 3000000);
    expect(watch.take(3000000), isEmpty);
    watch.restart();
    watch.engine([record(1)], null, 4000000);
    expect(watch.take(4000000), hasLength(1));
    watch.engine([record(1), record(2), record(3)], null, 4500000);
    expect(watch.take(4500000), hasLength(2));
    // Without restart(): the serials went down, so the engine started over.
    watch.engine([record(1), record(1, kind: 2)], null, 5000000);
    expect(watch.take(5000000), hasLength(2));
  });

  test('At most one event per spacing; the rest are counted in the next', () {
    final watch = StallWatch(hostCoverUs: 0);
    watch.engine([record(1), record(2), record(3)], null, 1000000);
    expect(watch.take(1000000), hasLength(1));
    watch.engine([record(4)], null, 4000000);
    final next = watch.take(4000000);
    expect(next, hasLength(1));
    expect(next.single['stallDropped'], 2);
  });

  test('Malformed records are ignored', () {
    final watch = StallWatch(hostCoverUs: 0);
    watch.engine([
      [1, 1],
      'x',
      [3, 1, 1000, 0, 1, 8, 8, 3, 5, 2, 18000, 1, 0, 0],
      [1, 1, -5, 0, 1, 8, 8, 3, 5, 2, 18000, 1, 0, 0],
    ], null, 1000000);
    expect(watch.take(1000000), isEmpty);
  });

  group('Idle screen (stall-v2)', () {
    // The engine's record with the Host's spacing of the two frames (15 fields).
    List<int> shown(int serial, {required int gapMs, required int ptsGapMs, int key = 0}) => [
      1, serial, gapMs, 0, key, 0, 1, 1, 0, 1, 4000, 1, 0, 0, ptsGapMs,
    ];
    Map<String, dynamic> hostWindow({int changeLateMs = 0, int keyRequests = 0}) => {
      'stall': {'encodeGapMs': 1004, 'captureGapMs': 0, 'changeLateMs': changeLateMs, 'keyRequests': keyRequests},
      'udpBacklogKeys': 0, 'udpClientKeys': 0, 'udpRefused': 0,
    };

    /// Two minutes of a still desktop: a refresh every second (1000-1040 ms
    /// shown apart, stamped about 1008 ms apart), a Host window every second.
    /// [extra] may replace one second's record and Host window.
    (List<Map<String, int>>, int) run(
      StallWatch watch, {
      int? at,
      List<int> Function(int serial)? extra,
      Map<String, dynamic>? extraHost,
      Map<String, int> Function(int second)? udp,
    }) {
      final rows = <Map<String, int>>[];
      var stalls = 0;
      for (var s = 1; s <= 120; s++) {
        final nowUs = s * 1000000;
        watch.host(s == at && extraHost != null ? extraHost : hostWindow(), nowUs - 300000);
        final record = s == at && extra != null ? extra(s) : shown(s, gapMs: 1000 + (s % 3) * 20, ptsGapMs: 1008);
        watch.engine([record], udp?.call(s) ?? {'udpGaps': 0, 'udpKeyRequests': 0}, nowUs);
        rows.addAll(watch.take(nowUs));
        stalls += watch.takeWindow().$1;
      }
      return (rows, stalls);
    }

    test('An idle desktop with 1 s refreshes produces no stall row and counts no stall', () {
      final (rows, stalls) = run(StallWatch());
      expect(rows, isEmpty);
      expect(stalls, 0);
      // Without the Host's stall object (a Host before stall-v2) as well.
      final old = StallWatch();
      for (var s = 1; s <= 30; s++) {
        old.host({}, s * 1000000 - 300000);
        old.engine([shown(s, gapMs: 1010, ptsGapMs: 1004)], null, s * 1000000);
        expect(old.take(s * 1000000), isEmpty);
      }
      expect(old.summary(), isNull);
    });

    test('A real 600 ms gap while the picture changed is exactly one row', () {
      // The Host stamped the two frames 16 ms apart: the way here added 584 ms.
      final (rows, stalls) = run(
        StallWatch(),
        at: 30,
        extra: (serial) => shown(serial, gapMs: 600, ptsGapMs: 16),
      );
      expect(rows, hasLength(1));
      expect(rows.single['stallMs'], 600);
      expect(rows.single['stallPtsGapMs'], 16);
      expect(rows.single.keys.every(streamStallFields.contains), isTrue);
      expect(stalls, 1);
    });

    test('A gap the Host owes while the picture changed, and one with lost video, still count', () {
      // Capture held a changed picture 610 ms before its encode.
      final (late, _) = run(
        StallWatch(),
        at: 40,
        extra: (serial) => shown(serial, gapMs: 640, ptsGapMs: 620),
        extraHost: hostWindow(changeLateMs: 610),
      );
      // The idle second before it overlaps the same Host window: its 1 s
      // spacing is a refresh, not that wait, and sends nothing.
      expect(late, hasLength(1));
      expect(late.single['stallMs'], 640);
      expect(late.single['hostChangeLateMs'], 610);
      // The same spacing with nothing changed on the Host (a pause in typing) is idle.
      final (pause, _) = run(StallWatch(), at: 40, extra: (serial) => shown(serial, gapMs: 640, ptsGapMs: 620));
      expect(pause, isEmpty);
      // A refresh whose neighbours were lost on UDP (the leg gave datagrams up).
      final (lost, _) = run(
        StallWatch(),
        at: 50,
        udp: (s) => {'udpGaps': s < 50 ? 0 : 4, 'udpKeyRequests': 0},
      );
      expect(lost, hasLength(1));
      expect(lost.single['stallUdpLost'], 4);
      // The Host missed its own refresh (stamped 1.6 s apart).
      final (missed, _) = run(StallWatch(), at: 60, extra: (serial) => shown(serial, gapMs: 1610, ptsGapMs: 1600));
      expect(missed, hasLength(1));
    });

    test('A key frame asked for near a refresh is no stall unless video came back at a key frame', () {
      // Field (12-15): a UDP route that opened 3.2 s after a resize made the
      // Host ask itself for a key frame; the window covering an ordinary
      // refresh (1007 ms shown, 1006 ms stamped) carried that request.
      final (rows, stalls) = run(StallWatch(), at: 30, extraHost: hostWindow(keyRequests: 1));
      expect(rows, isEmpty);
      expect(stalls, 0);
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 1007, 'stallPtsGapMs': 1006, 'stallKey': 0, 'hostKeyRequests': 1}), isTrue);
      // Video the relay skipped for a client that fell behind comes back only
      // at a key frame: that gap still counts.
      final (skipped, skippedStalls) = run(
        StallWatch(),
        at: 40,
        extra: (serial) => shown(serial, gapMs: 640, ptsGapMs: 620, key: 1),
        extraHost: hostWindow(keyRequests: 1),
      );
      expect(skipped, hasLength(1));
      expect(skipped.single['stallKey'], 1);
      expect(skipped.single['hostKeyRequests'], 1);
      expect(skippedStalls, 1);
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 1007, 'stallPtsGapMs': 1006, 'stallKey': 1, 'hostKeyRequests': 1}), isFalse);
      // A record without the key field is taken as one.
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 1007, 'stallPtsGapMs': 1006, 'hostKeyRequests': 1}), isFalse);
      // The same key frame with no request around it is an ordinary refresh.
      final (plain, _) = run(StallWatch(), at: 40, extra: (serial) => shown(serial, gapMs: 640, ptsGapMs: 620, key: 1));
      expect(plain, isEmpty);
    });

    test('A key frame asked for on a still picture that came by UDP is no stall', () {
      // Field (12-18): a window shown again after a while out of sight asked
      // for a key frame; the Host had encoded one picture a second until then.
      const shownAgain = {
        'stallKind': 1, 'stallMs': 1000, 'stallPtsGapMs': 945, 'stallKey': 1, 'hostKeyRequests': 1,
        'hostEncodeGapMs': 949, 'udpActivePath': 1,
      };
      expect(StallWatch.idle(shownAgain), isTrue);
      // The Host did encode in between, or does not say: what came was lost.
      expect(StallWatch.idle({...shownAgain, 'hostEncodeGapMs': 500}), isFalse);
      expect(StallWatch.idle({...shownAgain}..remove('hostEncodeGapMs')), isFalse);
      // On the WebSocket path the relay may have skipped video up to the key frame.
      expect(StallWatch.idle({...shownAgain, 'udpActivePath': 0}), isFalse);
      expect(StallWatch.idle({...shownAgain}..remove('udpActivePath')), isFalse);
      // Lost datagrams, and a frame late on its way, count as before.
      expect(StallWatch.idle({...shownAgain, 'stallUdpLost': 2}), isFalse);
      expect(StallWatch.idle({...shownAgain, 'stallMs': 1200}), isFalse);

      // The session's own order: the path is known before the gap is judged.
      // A gap that began on WebSocket counts, also where UDP opened before it was judged.
      for (final (before, judged) in [(1, 1), (1, 0), (0, 1), (0, 0)]) {
        final watch = StallWatch();
        watch.engine(null, {'udpGaps': 0, 'udpActivePath': before}, 900000);
        watch.host(hostWindow(keyRequests: 1), 1900000);
        watch.engine([shown(1, gapMs: 1000, ptsGapMs: 1000, key: 1)], {'udpGaps': 0, 'udpActivePath': judged}, 2000000);
        final rows = watch.take(3300000, udpActivePath: judged);
        expect(rows, hasLength(before == 1 && judged == 1 ? 0 : 1), reason: '$before then $judged');
        if (rows.isNotEmpty) expect(rows.single['udpActivePath'], judged);
      }
    });

    test('A picture that changes four times a second is its own pace, not a stall', () {
      // Field rows of one working session: the Host stamped the two frames
      // 184-249 ms apart and the way added 1-76 ms.
      for (final (gapMs, ptsGapMs) in [(250, 246), (250, 249), (257, 184), (279, 203), (261, 234), (254, 218), (263, 221)]) {
        final (rows, stalls) = run(StallWatch(), at: 30, extra: (serial) => shown(serial, gapMs: gapMs, ptsGapMs: ptsGapMs));
        expect(rows, isEmpty, reason: '$gapMs ms shown, $ptsGapMs ms stamped');
        expect(stalls, 0);
      }
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 250, 'stallPtsGapMs': 246}), isTrue);
    });

    test('The same slow picture still counts when the way made it late or video was lost', () {
      // 100 ms or more added on the way (a late arrival the watch keeps).
      final (late, lateStalls) = run(StallWatch(), at: 30, extra: (serial) => shown(serial, gapMs: 300, ptsGapMs: 200));
      expect(late, hasLength(1));
      expect(late.single['stallMs'], 300);
      expect(lateStalls, 1);
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 299, 'stallPtsGapMs': 200}), isTrue);
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 300, 'stallPtsGapMs': 200}), isFalse);
      // Datagrams given up and a key frame asked for during the gap (field row: 309 ms shown, 291 ms stamped).
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 309, 'stallPtsGapMs': 291, 'stallUdpLost': 4, 'stallUdpKeys': 2}), isFalse);
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 277, 'stallPtsGapMs': 240, 'stallUdpKeys': 1}), isFalse);
      // A fast picture: the whole gap is the way's.
      expect(StallWatch.idle({'stallKind': 1, 'stallMs': 250, 'stallPtsGapMs': 16}), isFalse);
      // Flutter did not take a waiting frame: always a stall.
      expect(StallWatch.idle({'stallKind': 2, 'stallMs': 250, 'stallPtsGapMs': 246}), isFalse);
    });
  });

  test('Rows are capped per minute; the rest are counted in the next row', () {
    final watch = StallWatch(hostCoverUs: 0);
    final rows = <Map<String, int>>[];
    // A real stall every 3 s for a minute (the 2 s spacing alone allows all 20).
    for (var i = 0; i < 20; i++) {
      final nowUs = (1 + 3 * i) * 1000000;
      watch.engine([record(i + 1)], null, nowUs);
      rows.addAll(watch.take(nowUs));
    }
    expect(rows, hasLength(6));
    expect(watch.takeWindow().$1, 20, reason: 'every stall still counts in the window');
    watch.engine([record(21)], null, 70000000);
    final next = watch.take(70000000);
    expect(next, hasLength(1));
    expect(next.single['stallDropped'], 14);
  });

  test('Rows are capped per session; the rest are one closing row', () {
    final watch = StallWatch(hostCoverUs: 0);
    final rows = <Map<String, int>>[];
    // 40 real stalls, one every 15 s (no per-minute cap reached).
    for (var i = 0; i < 40; i++) {
      final nowUs = (1 + 15 * i) * 1000000;
      watch.engine([record(i + 1)], null, nowUs);
      rows.addAll(watch.take(nowUs));
    }
    expect(rows, hasLength(30));
    expect(rows.every((row) => row['stallDropped'] == 0), isTrue);
    expect(watch.summary(), {'stallDropped': 10});
    expect(watch.summary(), isNull, reason: 'counted once');
  });

  test('Diagnostics keep only stall fields in a streamStall row', () async {
    final sent = <Map<String, Object?>>[];
    final diagnostics = ClientDiagnostics(
      desktopId: 'pve-149',
      send: (report) async {
        sent.add(report);
        return DiagnosticDelivery.accepted;
      },
    );
    diagnostics.record('streamStall', values: {'stallMs': 300, 'stallText': 1, 'samples': 2});
    await diagnostics.flush();
    final rows = sent.expand((r) => r['events']! as List).cast<Map<String, Object?>>();
    final stall = rows.firstWhere((row) => row['event'] == 'streamStall');
    expect(stall['values'], {'stallMs': 300});
    diagnostics.close();
  });
}
