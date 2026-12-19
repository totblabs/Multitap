// Regression: real production RemoteSession public socket/resize/
// compose paths; no native OS cursor, Host, network, or input call.
import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

import 'package:flutter/foundation.dart' show debugPrintSynchronously;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_cursor.dart';
import 'package:multitap_client/data/remote_session.dart';

import 'remote_cursor_test.dart' show cursorPacket, shapeRecord, stateRecord;
import 'remote_session_test.dart' show SessionMedia, SessionSocket;
import 'viewport_session_test.dart' show startInfo;

// Mirrors the current native CursorPresenter::Reset/Apply epoch/cache and
// successful-void S_FALSE contract. This adapter does not test a real HWND,
// cursor factory, capture probe, OS hit-test, or physical presentation.
class NativeSemanticsMedia extends SessionMedia implements RemoteCursorMedia {
  final attempts = <Map<String, Object?>>[];
  final shapes = <int>{};
  int? nativeEpoch;
  int lastShapeId = 0, activeId = 0, texture = 0, decoded = 0;
  int polls = 0;
  Completer<void>? reportGate;
  bool stateSeen = false, visible = false;

  @override
  Future<int> start(int width, int height) async {
    texture = 40 + ++starts;
    nativeEpoch = null;
    shapes.clear();
    lastShapeId = activeId = decoded = 0;
    stateSeen = visible = false;
    return texture;
  }

  @override
  Future<void> push(Uint8List packet) async {
    await super.push(packet);
    if (packet[0] == 1) decoded++;
  }

  @override
  Future<Map<String, dynamic>> stats() async {
    polls++;
    final gate = reportGate;
    if (gate != null) await gate.future;
    return {...await super.stats(), 'decodedFrames': decoded};
  }

  @override
  Future<void> cursorView(CursorView view) async {}

  @override
  Future<void> cursor(int epoch, Uint8List record) async {
    final attempt = <String, Object?>{
      'texture': texture,
      'epoch': epoch,
      'type': record[0],
      'id': ByteData.sublistView(record).getUint32(4, Endian.little),
    };
    attempts.add(attempt);
    if (!validCursorRecord(record) || epoch < 0 || epoch > 65535) {
      attempt['result'] = 'rejected';
      throw PlatformException(code: 'invalid_cursor');
    }
    if (nativeEpoch != null && epoch < nativeEpoch!) {
      attempt['result'] = 'ignored_stale_success_void';
      return;
    }
    final id = attempt['id'] as int;
    if (record[0] == cursorShapeRecord) {
      if (id <= lastShapeId) {
        attempt['result'] = 'rejected';
        throw PlatformException(code: 'invalid_cursor');
      }
      nativeEpoch = epoch;
      lastShapeId = id;
      shapes.add(id);
      attempt['result'] = 'applied';
      return;
    }
    final nextVisible = record[1] & 1 != 0;
    if (nextVisible ? id < 1 || id > lastShapeId : id != 0) {
      attempt['result'] = 'rejected';
      throw PlatformException(code: 'invalid_cursor');
    }
    nativeEpoch = epoch;
    visible = nextVisible;
    activeId = id;
    stateSeen = true;
    if (visible && !shapes.contains(id)) {
      attempt['result'] = 'rejected_missing_shape';
      throw PlatformException(code: 'invalid_cursor');
    }
    attempt['result'] = 'applied';
  }
}

Uint8List video({required int epoch, bool key = false}) => Uint8List.fromList([
  1,
  key ? 1 : 0,
  epoch & 255,
  epoch >> 8,
  ...List<int>.filled(8, 0),
  0,
  0,
  0,
  1,
  key ? 0x65 : 0x41,
]);

Future<void> runCase(
  WidgetTester tester, {
  required bool oldVisible,
  required bool resize,
  bool delayed = false,
}) async {
  final socket = SessionSocket(), media = NativeSemanticsMedia();
  final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: 'held-epoch-fixture',
      webSocketUrl: Uri.parse('wss://fixture.invalid/held-epoch-fixture'),
      cursor: true,
      cursorCompose: true,
      relativeMouse: true,
      epochMedia: true,
      viewportProvisioning: true,
    ),
    token: 'fixture',
    media: media,
    clock: tester.binding.clock.stopwatch()..start(),
    dialer: (_, _) async => socket,
  );
  bool? resizeResult;
  Future<void>? resizing;
  final defects = <String>[];
  final running = session.start();
  try {
    // Drain the socket and decoder microtasks without advancing the clock.
    await tester.pump();
    socket.incoming.add(jsonEncode(startInfo));
    await tester.pump();
    socket.incoming.add(video(epoch: 0, key: true));
    socket.incoming.add(cursorPacket(shapeRecord(1)));
    socket.incoming.add(cursorPacket(stateRecord(true, 1)));
    await tester.pump();
    expect(session.localCursorFallback, isFalse);
    expect(media.nativeEpoch, 0);

    expect(session.composeCursor(true), isTrue);
    socket.incoming.add(cursorPacket(stateRecord(false, 0)));
    await tester.pump();
    expect(session.remoteCursorHidden, isTrue);
    expect(session.composeCursor(false), isTrue);
    if (oldVisible) socket.incoming.add(cursorPacket(shapeRecord(2)));
    socket.incoming.add(
      cursorPacket(stateRecord(oldVisible, oldVisible ? 2 : 0)),
    );
    await tester.pump();
    expect(session.cursorSettling, isTrue);
    final heldAt = media.attempts.length;

    if (resize) {
      resizing = session.resizeViewport(1346, 812).then((result) {
        resizeResult = result;
      });
      await tester.pump();
      final requestId =
          socket.sent.lastWhere(
                (event) => event['type'] == 'stream.resize',
              )['requestId']
              as String;
      socket.incoming.add(
        jsonEncode({
          'type': 'stream.resizing',
          'requestId': requestId,
          'resizeId': 'held-epoch-resize',
          'epoch': 1,
          'width': 1346,
          'height': 812,
          'fps': 60,
          'monitor': '0',
          'timeoutMs': 90000,
        }),
      );
      await tester.pump();
      socket.incoming.add(
        jsonEncode({
          'type': 'stream.info',
          'codec': 'h264',
          'sessionId': 'held-epoch-fixture',
          'requestId': requestId,
          'resizeId': 'held-epoch-resize',
          'epoch': 1,
          'width': 1346,
          'height': 812,
          'sourceWidth': 1346,
          'sourceHeight': 812,
          'fpsTarget': 60,
        }),
      );
      await tester.pump();
      expect(session.textureId, 42);
      expect(media.nativeEpoch, isNull, reason: 'native Reset at actual start');
      expect(session.localCursorFallback, isTrue);
      expect(session.resizing, isTrue);
    }

    // No measured RTT in this fixture. Exercise the real compose-off timer
    // on either side of its deadline, then keep the original 320 ms sample.
    await tester.pump(const Duration(milliseconds: 249));
    expect(session.cursorSettling, isTrue);
    expect(media.attempts, hasLength(heldAt));
    await tester.pump(const Duration(milliseconds: 1));
    expect(session.cursorSettling, isFalse);
    await tester.pump(const Duration(milliseconds: 70));
    final replayed = media.attempts.skip(heldAt).toList();
    final beforeCurrentIdr = <String, Object?>{
      'resize': resize,
      'oldVisible': oldVisible,
      'texture': session.textureId,
      'resizing': session.resizing,
      'settling': session.cursorSettling,
      'localFallback': session.localCursorFallback,
      'remoteHidden': session.remoteCursorHidden,
      'nativeEpoch': media.nativeEpoch,
      'nativeVisible': media.visible,
      'nativeId': media.activeId,
      'attemptsAfterHold': replayed,
    };
    if (resize) {
      if (replayed.isNotEmpty) {
        defects.add('retired held epoch reached new native texture');
      }
      if (!session.localCursorFallback) {
        defects.add(
          'retired held STATE established new texture readiness before current IDR',
        );
      }
      if (media.nativeEpoch != null) {
        defects.add('new native texture adopted retired capture epoch');
      }
    } else {
      expect(replayed.length, oldVisible ? 2 : 1);
      expect(session.localCursorFallback, isFalse);
      expect(media.nativeEpoch, 0);
      expect(media.visible, oldVisible);
    }

    final currentEpoch = resize ? 1 : 0;
    final pollsBeforeIdr = media.polls;
    if (delayed) media.reportGate = Completer<void>();
    socket.incoming.add(video(epoch: currentEpoch, key: true));
    socket.incoming.add(cursorPacket(shapeRecord(3), epoch: currentEpoch));
    socket.incoming.add(
      cursorPacket(stateRecord(true, 3), epoch: currentEpoch),
    );
    await tester.pump();
    if (resize) {
      expect(media.decoded, 1);
      await tester.pump(const Duration(milliseconds: 49));
      expect(media.polls, pollsBeforeIdr);
      expect(session.resizing, isTrue);
      expect(resizeResult, isNull);
      await tester.pump(const Duration(milliseconds: 1));
      expect(media.polls, pollsBeforeIdr + 1);
      expect(session.resizing, delayed);
      await tester.pump(const Duration(milliseconds: 30));
      if (delayed) {
        // A decoded frame may already exist while the same status call
        // is still in flight. The resize must wait for that response.
        expect(session.resizing, isTrue);
        expect(resizeResult, isNull);
        expect(media.polls, pollsBeforeIdr + 1);
        media.reportGate!.complete();
        await tester.pump();
        expect(media.polls, pollsBeforeIdr + 1);
      }
    } else {
      await tester.pump(const Duration(milliseconds: 80));
    }
    // Exactly 80 ms after the current IDR, including the delayed reply.
    expect(session.frameReady, isTrue);
    expect(session.resizing, isFalse);
    if (resize) expect(resizeResult, isTrue);
    expect(session.localCursorFallback, isFalse);
    expect(session.remoteCursorHidden, isFalse);
    expect(media.nativeEpoch, currentEpoch);
    expect(media.activeId, 3);
    final currentAttempts = media.attempts.length;
    if (resize) {
      // Retired packets on the public wire are filtered before native.
      socket.incoming.add(cursorPacket(stateRecord(false, 0), epoch: 0));
      await tester.pump();
      expect(media.attempts.length, currentAttempts);
      expect(session.localCursorFallback, isFalse);
      expect(session.remoteCursorHidden, isFalse);
    }
    debugPrintSynchronously(
      'CURSOR_EPOCH_OBSERVATION ${jsonEncode({
        'beforeCurrentIdr': beforeCurrentIdr,
        'afterCurrentIdr': {'texture': session.textureId, 'localFallback': session.localCursorFallback, 'nativeEpoch': media.nativeEpoch, 'nativeId': media.activeId, 'frameReady': session.frameReady, 'resizeComplete': !session.resizing, 'currentCursorRecovered': true, 'staleWireFiltered': resize},
        'defects': defects,
      })}',
    );
    expect(
      defects,
      isEmpty,
      reason: 'Only a current-epoch cursor STATE may establish current texture readiness.',
    );
  } finally {
    final gate = media.reportGate;
    if (gate != null && !gate.isCompleted) gate.complete();
    final closing = session.close();
    await tester.pump();
    await closing;
    await running;
    if (resizing != null) await resizing;
    await media.events.close();
    await tester.pump();
  }
}

void main() {
  testWidgets(
    'Shapes and the last state that come before the key frame wait for it',
    (tester) async {
      final socket = SessionSocket(), media = NativeSemanticsMedia();
      final session = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'early-cursor-fixture',
          webSocketUrl: Uri.parse('wss://fixture.invalid/early-cursor-fixture'),
          cursor: true,
          epochMedia: true,
          viewportProvisioning: true,
        ),
        token: 'fixture',
        media: media,
        clock: tester.binding.clock.stopwatch()..start(),
        dialer: (_, _) async => socket,
      );
      final running = session.start();
      await tester.pump();
      socket.incoming.add(jsonEncode(startInfo));
      await tester.pump();
      // What a lost connection took with it is sent again ahead of the new
      // picture (session-resume-v1).
      for (final record in [
        shapeRecord(1),
        stateRecord(true, 1),
        shapeRecord(2),
        stateRecord(true, 2),
      ]) {
        socket.incoming.add(cursorPacket(record));
      }
      await tester.pump();
      expect(media.attempts, isEmpty);
      expect(session.localCursorFallback, isTrue);
      socket.incoming.add(video(epoch: 0));
      await tester.pump();
      expect(media.attempts, isEmpty, reason: 'not its key frame');
      socket.incoming.add(video(epoch: 0, key: true));
      await tester.pump();
      expect(
        [
          for (final attempt in media.attempts)
            (attempt['type'], attempt['id'], attempt['result']),
        ],
        [
          (cursorShapeRecord, 1, 'applied'),
          (cursorShapeRecord, 2, 'applied'),
          (cursorStateRecord, 2, 'applied'),
        ],
      );
      expect(session.localCursorFallback, isFalse);
      expect(session.remoteCursorHidden, isFalse);
      // Once: the next key frame brings nothing back.
      socket.incoming.add(video(epoch: 0, key: true));
      await tester.pump();
      expect(media.attempts, hasLength(3));
      final closing = session.close();
      await tester.pump();
      await closing;
      await running;
      await media.events.close();
      await tester.pump();
    },
  );

  for (final oldVisible in [false, true]) {
    testWidgets(
      'same epoch compose-off preserves ${oldVisible ? 'visible' : 'hidden'} held cursor',
      (tester) => runCase(tester, oldVisible: oldVisible, resize: false),
    );
    testWidgets(
      'resize retires ${oldVisible ? 'SHAPE+visible STATE' : 'hidden STATE'} held by compose-off',
      (tester) => runCase(tester, oldVisible: oldVisible, resize: true),
    );
    testWidgets(
      'resize waits for a late decoder reply with old visible=$oldVisible',
      (tester) =>
          runCase(tester, oldVisible: oldVisible, resize: true, delayed: true),
    );
  }
}
