// decoder-prestart-v1: the session asks its media engine to start the decoder
// while it still waits for a stream info: at the start, before the relay dial
// returns, and at a viewport request. The hint failing changes nothing.
// NativeRemoteMedia sends it to the Windows runner only. Socket and decoder
// are fixtures: no native decoder or timing is proved here (see
// test/native/decoder_prestart_smoke.cpp).
import 'dart:async';
import 'dart:convert';

import 'package:fake_async/fake_async.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/remote_session.dart';

import 'remote_session_test.dart' show SessionSocket, flush, packet;
import 'viewport_hold_test.dart' show HoldMedia, requestId;
import 'viewport_session_test.dart' show connection, startInfo;

class PrestartMedia extends HoldMedia implements DecoderPrestartMedia {
  PrestartMedia({this.refuse = false});
  final bool refuse;
  final prepared = <List<int>>[];
  @override
  Future<void> prepareDecoder(
    int width,
    int height,
    int fps,
    int outputs,
  ) async {
    prepared.add([width, height, fps, outputs]);
    if (refuse) throw PlatformException(code: 'invalid_arguments');
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  for (final refuse in [false, true]) {
    test('The decoder is prepared before the dial returns and before a '
        'viewport request (refused hint: $refuse)', () async {
      final socket = SessionSocket(), media = PrestartMedia(refuse: refuse);
      List<List<int>>? atDial;
      final session = RemoteSession(
        connection: connection,
        token: 'fixture-only',
        media: media,
        dialer: (_, _) async {
          atDial = [...media.prepared];
          return socket;
        },
      );
      final running = session.start();
      await flush();
      // No viewport or track plan known: the default guess at the session's rate.
      expect(atDial, [
        [1920, 1080, 60, 1],
      ]);
      socket.incoming.add(jsonEncode(startInfo));
      await flush();
      socket.incoming.add(packet());
      await flush();
      expect(session.textureId, 41, reason: 'the stream starts either way');
      final result = session.resizeViewport(1346, 812);
      await flush();
      requestId(socket);
      expect(media.prepared.last, [1346, 812, 60, 1]);
      expect(media.prepared, hasLength(2));
      await session.close();
      await running;
      expect(await result, isFalse);
      await media.events.close();
    });
  }

  test('NativeRemoteMedia sends prepareDecoder on Windows only', () async {
    const channel = MethodChannel('multitap/remote');
    final calls = <MethodCall>[];
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (call) async {
          calls.add(call);
          return null;
        });
    addTearDown(
      () => TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(channel, null),
    );
    final media = NativeRemoteMedia();
    debugDefaultTargetPlatformOverride = TargetPlatform.android;
    await media.prepareDecoder(2560, 1440, 60, 2);
    expect(calls, isEmpty);
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    await media.prepareDecoder(2560, 1440, 60, 2);
    debugDefaultTargetPlatformOverride = null;
    expect(calls.single.method, 'prepareDecoder');
    expect(calls.single.arguments, {
      'width': 2560,
      'height': 1440,
      'fps': 60,
      'outputs': 2,
      'hardwareDecode': true,
    });
  });

  group('gpu-prepare-v1', () {
    const channel = MethodChannel('multitap/remote');
    final calls = <MethodCall>[];
    var ready = <Object?>[], answer = Duration.zero;
    setUp(() {
      calls.clear();
      ready = [true];
      answer = Duration.zero;
      debugDefaultTargetPlatformOverride = TargetPlatform.windows;
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(channel, (call) async {
            calls.add(call);
            switch (call.method) {
              case 'gpuPrepared':
                return ready.length > 1 ? ready.removeAt(0) : ready.single;
              case 'start':
                await Future<void>.delayed(answer);
                return 41;
              case 'startTracks':
                return {'0': 41, '1': 42};
              default:
                return null;
            }
          });
    });
    tearDown(() {
      debugDefaultTargetPlatformOverride = null;
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(channel, null);
    });
    List<String> methods() => [for (final call in calls) call.method];
    Map<Object?, Object?> arguments(String method) =>
        calls.lastWhere((call) => call.method == method).arguments
            as Map<Object?, Object?>;

    test('a start waits until the card is ready, and asks only after a '
        'preparation', () async {
      final media = NativeRemoteMedia();
      expect(await media.start(640, 360), 41);
      expect(methods(), ['start'], reason: 'nothing was asked to be prepared');
      await media.prepareDecoder(640, 360, 60, 1);
      ready = [false, false, true];
      expect(await media.start(640, 360), 41);
      expect(methods(), [
        'start',
        'prepareDecoder',
        'gpuPrepared',
        'gpuPrepared',
        'gpuPrepared',
        'start',
      ]);
      expect(arguments('start')['hardwareDecode'], isTrue);
      expect(await media.start(640, 360), 41);
      expect(methods().where((m) => m == 'gpuPrepared'), hasLength(3));
    });

    test('a card that is not ready in time leaves this stream to the CPU; the '
        'next start asks again', () async {
      final media = NativeRemoteMedia();
      await media.prepareDecoder(640, 360, 60, 1);
      ready = [false];
      final waited = Stopwatch()..start();
      expect(await media.startTracks({'topology': 1}), {'0': 41, '1': 42});
      expect(
        waited.elapsed,
        greaterThanOrEqualTo(NativeRemoteMedia.cardWait),
      );
      expect(waited.elapsed, lessThan(const Duration(milliseconds: 4500)));
      expect(arguments('startTracks')['hardwareDecode'], isFalse);
      ready = [true];
      expect(await media.restart(640, 360), 41);
      expect(arguments('start')['hardwareDecode'], isTrue);
    });

    test('a stream that never uses the card waits for nothing', () async {
      final media = NativeRemoteMedia(hardwareDecode: false);
      await media.prepareDecoder(640, 360, 60, 1);
      expect(arguments('prepareDecoder')['hardwareDecode'], isFalse);
      ready = [false];
      expect(await media.start(640, 360), 41);
      expect(methods(), ['prepareDecoder', 'start']);
    });

    test('a session closed while its start waits never starts', () async {
      final media = NativeRemoteMedia();
      await media.prepareDecoder(640, 360, 60, 1);
      ready = [false];
      final start = media.start(640, 360);
      final refused = expectLater(
        start,
        throwsA(
          isA<PlatformException>().having(
            (error) => error.code,
            'code',
            'session_replaced',
          ),
        ),
      );
      await Future<void>.delayed(const Duration(milliseconds: 40));
      await media.stop();
      await refused;
      expect(methods(), isNot(contains('start')));
    });
  });

  for (final (late, starts) in [(5300, true), (7000, false)]) {
    test('a start that answers after $late ms '
        '${starts ? 'is used' : 'ends the connection'}', () {
      fakeAsync((async) {
        final socket = SessionSocket();
        final media = LateMedia(Duration(milliseconds: late));
        final session = RemoteSession(
          connection: connection,
          token: 'fixture-only',
          media: media,
          dialer: (_, _) async => socket,
        );
        unawaited(session.start());
        async.flushMicrotasks();
        socket.incoming.add(jsonEncode(startInfo));
        async.elapse(const Duration(milliseconds: 6500));
        expect(session.textureId, starts ? 41 : isNull);
        unawaited(session.close());
        async.elapse(const Duration(seconds: 5));
      });
    });
  }
}

/// A media engine whose start answers after [late].
class LateMedia extends HoldMedia {
  LateMedia(this.late);
  final Duration late;
  @override
  Future<int> start(int width, int height) async {
    await Future<void>.delayed(late);
    return super.start(width, height);
  }
}
