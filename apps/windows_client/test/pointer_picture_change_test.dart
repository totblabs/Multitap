// Real RemoteView pointer dispatch and RemoteSession media transitions.
// The socket, Windows texture registration and decoder are simulated.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/initial_viewport.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_size.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, packet;
import 'viewport_hold_test.dart' show HoldMedia;
import 'viewport_session_test.dart' show startInfo;

const _id = 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa';
final _source = InitialViewport(
  width: 1280,
  height: 720,
  fps: 60,
  preserveEncoderLimits: true,
);
final _preparation = {
  ..._source.toJson(),
  'protocol': initialViewportProtocol,
  'sessionId': _id,
  'requestId': 'bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb',
  'resizeId': 'cccccccc-cccc-cccc-cccc-cccccccccccc',
  'epoch': 1,
};

class _PictureMedia extends HoldMedia implements PictureChangeMedia {
  Completer<bool>? restoration;

  @override
  Future<bool> capture(bool enabled) {
    final request = restoration;
    if (!enabled || request == null) return super.capture(enabled);
    restoration = null;
    return request.future;
  }

  @override
  Future<int> restart(int width, int height) => start(width, height);
}

class _PictureFixture {
  final socket = SessionSocket();
  final media = _PictureMedia();
  late final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: _id,
      webSocketUrl: Uri.parse('wss://fixture.invalid/api/v1/sessions/$_id'),
      epochMedia: true,
      viewportProvisioning: true,
      viewportEncoderLimits: true,
      initialViewport: InitialViewportPreparation.fromJson(
        _preparation,
        sessionId: _id,
        requested: _source,
      ),
      streamSize: const DecoderLimits(
        maxWidth: 3840,
        maxHeight: 3840,
        maxPixels: 8294400,
        maxPixelRate: 0,
      ),
    ),
    token: 'fixture',
    media: media,
    dialer: (_, _) async => socket,
  );
  late TestGesture mouse;
  late Offset point;

  Iterable<dynamic> get buttons => socket.sent
      .where((e) => e['event'] == 'button' && e['button'] == 'left')
      .map((e) => e['down']);
  Iterable<dynamic> get wheels =>
      socket.sent.where((e) => e['event'] == 'wheel').map((e) => e['delta']);

  Future<void> mount(WidgetTester tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1280, 720);
    addTearDown(tester.view.resetDevicePixelRatio);
    addTearDown(tester.view.resetPhysicalSize);
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window'),
      (_) async => false,
    );
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window/events'),
      (_) async => null,
    );
    await tester.pumpWidget(
      MaterialApp(
        home: RemoteView(machine: machine(1), load: () async => session),
      ),
    );
    await tester.pump();
    await tester.pump();
    socket.incoming.add(jsonEncode({...startInfo, ..._preparation}));
    await tester.pump();
    socket.incoming.add(packet()..[2] = 1);
    await tester.pump();
    await tester.pump();
    expect(session.frameReady, isTrue);
    // Let the initial automatic window-size check finish before claiming.
    await tester.pump(const Duration(milliseconds: 250));
    await tester.pump(Duration.zero);
    await tester.pump(Duration.zero);
    expect(session.textureId, 41);
    point = tester.getCenter(find.byKey(const Key('remote-image-bounds')));
    mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: point);
    await mouse.down(point);
    await tester.pump();
    await tester.pump();
    await mouse.up();
    await tester.pump();
    expect(session.captured, isTrue);
    expect(session.remoteInputHeld, isFalse);
    socket.sent.clear();
  }

  void rescale() {
    // Only the encoder shrinks. The desktop and its coordinates are intact.
    socket.incoming.add(
      jsonEncode({
        ...startInfo,
        ..._preparation,
        'width': 1024,
        'height': 576,
        'encodeScale': 800,
        'encodeLimit': 'host_cpu',
      }),
    );
  }

  Future<void> change(WidgetTester tester, {required bool newEpoch}) async {
    Future<bool>? applied;
    if (newEpoch) {
      applied = session.resizeViewport(1300, 720);
      await tester.pump();
      final request = socket.sent.singleWhere(
        (e) => e['type'] == 'stream.resize',
      );
      final ack = {
        ...request,
        'type': 'stream.resizing',
        'resizeId': 'second-viewport',
        'epoch': 2,
      };
      socket.incoming.add(jsonEncode(ack));
      await tester.pump();
      expect(session.heldTextureId, 41);
      socket.incoming.add(
        jsonEncode({
          ...startInfo,
          ...ack,
          'type': 'stream.info',
          'sessionId': _id,
          'sourceWidth': 1300,
        }),
      );
    } else {
      rescale();
    }
    await tester.pump();
    await tester.pump();
    expect(session.textureId, 42);
    expect(session.pictureChanging, !newEpoch);
    expect(session.resizing, newEpoch);
    socket.incoming.add(packet()..[2] = newEpoch ? 2 : 1);
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 60));
    expect(session.pictureChanging, isFalse);
    expect(session.resizing, isFalse);
    final resets = socket.sent.where((e) => e['type'] == 'input.reset');
    if (applied != null) {
      expect(await applied, isTrue);
      expect(resets, isNotEmpty);
      expect(session.remoteInputHeld, isFalse);
      await session.capture(true);
      await tester.pump();
    } else {
      expect(resets, isEmpty);
      expect((session.sourceWidth, session.sourceHeight), (1280, 720));
      expect((session.width, session.height), (1024, 576));
    }
    expect(session.captured, isTrue);
  }

  Future<void> close(WidgetTester tester) async {
    await tester.pumpWidget(const SizedBox.shrink());
    unawaited(session.close());
    await tester.pump(const Duration(seconds: 3));
    await tester.pump();
    unawaited(media.events.close());
  }
}

void main() {
  for (final outcome in ['refused', 'error', 'timeout']) {
    testWidgets('Capture restoration releases held input once on $outcome', (
      tester,
    ) async {
      final fixture = _PictureFixture();
      try {
        await fixture.mount(tester);
        await fixture.mouse.down(fixture.point);
        fixture.media.events.add({
          'type': 'input',
          'event': 'key',
          'vk': 0xa2,
          'scan': 0x1d,
          'down': true,
          'extended': false,
        });
        await tester.pump();
        expect(fixture.buttons, [true]);
        expect(
          fixture.socket.sent.where((e) => e['event'] == 'key'),
          hasLength(1),
        );
        final restore = Completer<bool>();
        fixture.media.restoration = restore;
        fixture.rescale();
        await tester.pump();
        expect(fixture.media.restoration, isNull);
        expect(fixture.session.captured, isTrue);
        expect(fixture.session.remoteInputHeld, isTrue);
        if (outcome == 'timeout') {
          await tester.pump(const Duration(seconds: 2));
        } else if (outcome == 'error') {
          restore.completeError(StateError('capture unavailable'));
        } else {
          restore.complete(false);
        }
        await tester.pump();
        expect(fixture.session.captured, isFalse);
        final resets = fixture.socket.sent.where(
          (e) => e['type'] == 'input.reset',
        );
        expect(resets, hasLength(1));
        expect(fixture.session.remoteInputHeld, isFalse);
        await fixture.mouse.up();
        await fixture.session.capture(true);
        await tester.pump();
        if (!restore.isCompleted) restore.complete(false);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        expect(resets, hasLength(1));
        await fixture.mouse.down(fixture.point);
        await fixture.mouse.up();
        await tester.pump();
        expect(fixture.buttons, [true, true, false]);
        expect(fixture.session.remoteInputHeld, isFalse);
      } finally {
        await fixture.close(tester);
      }
    });
  }

  for (final newEpoch in [false, true]) {
    final change = newEpoch ? 'a new viewport epoch' : 'a same-epoch rescale';
    testWidgets('Mouse release without moving after $change', (tester) async {
      final fixture = _PictureFixture();
      try {
        await fixture.mount(tester);
        await fixture.mouse.down(fixture.point);
        await tester.pump();
        expect(fixture.buttons, [true]);
        expect(fixture.session.remoteInputHeld, isTrue);
        await fixture.change(tester, newEpoch: newEpoch);
        // A new epoch already released the Host button via input.reset.
        // A same-epoch decoder change still owes exactly one release.
        await fixture.mouse.up();
        await tester.pump();
        expect(fixture.buttons, [true, if (!newEpoch) false]);
        expect(fixture.session.remoteInputHeld, isFalse);
        fixture.socket.sent.clear();
        await fixture.mouse.down(fixture.point);
        await fixture.mouse.up();
        await tester.pump();
        expect(fixture.buttons, [true, false]);
      } finally {
        await fixture.close(tester);
      }
    });

    testWidgets('Cumulative trackpad motion after $change', (tester) async {
      final fixture = _PictureFixture();
      try {
        await fixture.mount(tester);
        final pad = await tester.createGesture(
          kind: PointerDeviceKind.trackpad,
        );
        final point = fixture.point;
        await pad.panZoomStart(point);
        await pad.panZoomUpdate(point, pan: const Offset(0, 12));
        expect(fixture.wheels, [30]);
        await fixture.change(tester, newEpoch: newEpoch);
        await pad.panZoomUpdate(point, pan: const Offset(0, 20));
        await pad.panZoomEnd();
        // The extra 8 logical pixels are 20 units. Never replay all 20 pixels.
        expect(fixture.wheels, [30, if (!newEpoch) 20]);
        fixture.socket.sent.clear();
        await pad.panZoomStart(point);
        await pad.panZoomUpdate(point, pan: const Offset(0, -8));
        await pad.panZoomEnd();
        expect(fixture.wheels, [-20]);
      } finally {
        await fixture.close(tester);
      }
    });
  }
}
