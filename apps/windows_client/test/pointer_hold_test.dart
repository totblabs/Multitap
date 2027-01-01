// pointer-hold-v1: 마우스 잠금 with this PC's own pointer. The state machine with a recorded runner, the exact connect
// gating, what a session sends and hears, and the picture's pointer handling. Injected HTTP, socket, media and runner:
// no network, VM, real cursor or raw input, and nothing here says a game works.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/launcher_memory.dart';
import 'package:multitap_client/data/relative_mouse.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_activity.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/video_geometry.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/session_panels.dart';
import 'package:multitap_client/ui/session_toolbar.dart';

import 'display_remote_test.dart' show machine;
import 'power_api_test.dart' show ApiClient;
import 'remote_cursor_test.dart'
    show CursorMedia, cursorPacket, shapeRecord, stateRecord;
import 'remote_session_test.dart' show SessionSocket, flush, packet;
import 'viewport_session_test.dart' show startInfo;

const _origin = 'https://fixture.invalid';
const _injectedNotice = '롤 같은 일부 게임에서는 안 움직일 수 있어요';
const _picture = Rect.fromLTWH(10, 20, 640, 360);
const _places = PointerStanding(device: true, movement: false);
const _moves = PointerStanding(device: true, movement: true);

/// The runner: what it was asked, in order.
class _Native implements RelativeMouseNative {
  final calls = <String>[];
  final pictures = <Rect>[];
  final words = <PointerStanding>[];
  bool accept = true, stands = true;
  Completer<bool>? gate;
  final standGates = <Completer<bool>>[];
  bool gateStands = false;
  void Function(String)? _listener;

  @override
  Future<RelativeMousePath?> engage(
    Rect? picture, {
    bool pin = false,
    bool conceal = false,
  }) async {
    calls.add('engage');
    return RelativeMousePath.injected;
  }

  @override
  Future<bool> hold(Rect picture) async {
    calls.add('hold');
    pictures.add(picture);
    return await (gate?.future ?? Future.value(accept));
  }

  @override
  Future<bool> stand(Rect picture, PointerStanding word) async {
    calls.add(word.movement ? 'movement' : 'places');
    pictures.add(picture);
    words.add(word);
    if (gateStands) {
      standGates.add(Completer());
      return standGates.last.future;
    }
    return stands;
  }

  @override
  Future<void> release() async => calls.add('release');
  @override
  Future<void> armKey(bool armed) async {}
  @override
  void listen(void Function(String event) onEvent) => _listener = onEvent;
  @override
  void dispose() {}
  void emit(String event) => _listener?.call(event);
}

class _Rig {
  _Rig({this.granted = true}) {
    control = RelativeMouseControl(
      native: native,
      picture: () => area,
      composed: () => true,
      held: () => granted,
      onChanged: () => changes.add(
        (control.holdsPointer, control.capturing, control.composedEngaged),
      ),
      onEngaged: () => notices++,
    );
  }
  final bool granted;
  final native = _Native();
  late final RelativeMouseControl control;
  Rect? area = _picture;
  // What the view reads at every change: the Host has the pointer, positions
  // must not be sent, the cursor is in the video.
  final changes = <(bool, bool, bool)>[];
  int notices = 0;

  void update({bool owned = true, bool available = true, bool paused = false, bool hidden = false}) =>
      control.update(
        available: available,
        hidden: hidden,
        owned: owned,
        over: true,
        paused: paused,
      );
  Future<void> click() async {
    update();
    control.pressed();
    await pumpEventQueue();
  }
}

class _Media extends CursorMedia {
  @override
  Future<Map<String, dynamic>> stats() async => {
    ...await super.stats(),
    'remoteSession': false,
  };
}

BrokerConnection _connection({bool hold = true, bool compose = true, bool lock = false}) =>
    BrokerConnection(
      sessionId: 'hold-session',
      webSocketUrl: Uri.parse('wss://fixture.invalid/api/v1/sessions/hold-session'),
      cursor: true,
      relativeMouse: true,
      cursorEcho: true,
      cursorCompose: compose,
      pointerHold: hold,
      lockStream: lock,
    );

Map<String, dynamic> _held({
  bool device = true,
  bool movement = false,
  double x = .5,
  double y = .5,
  double left = 0,
  double top = 0,
  double right = 1,
  double bottom = 1,
}) => {
  'type': 'pointer.held',
  'device': device,
  'movement': movement,
  'x': x,
  'y': y,
  'left': left,
  'top': top,
  'right': right,
  'bottom': bottom,
};

const _released = <String, Object>{'service': true, 'streaming': true};
const _capable = <String, Object>{
  ..._released,
  'cursorProtocol': 'cursor-v1',
  'relativeMouseProtocol': 'relative-mouse-v1',
  'cursorComposeProtocol': 'cursor-compose-v1',
  'pointerHoldProtocol': 'pointer-hold-v1',
};
Map<String, dynamic> _grant([Map<String, Object> more = const {}]) => {
  'sessionId': 'hold-session',
  'webSocketUrl': 'wss://fixture.invalid/api/v1/sessions/hold-session',
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  ...more,
};
const _granted = <String, Object>{
  'cursorProtocol': 'cursor-v1',
  'relativeMouseProtocol': 'relative-mouse-v1',
  'cursorComposeProtocol': 'cursor-compose-v1',
  'pointerHoldProtocol': 'pointer-hold-v1',
};

Future<(List<Map>, BrokerConnection)> _connect(
  Map<String, Object> capabilities,
  List<(int, Map<String, dynamic>)> replies,
) async {
  final client = ApiClient()
    ..responses.add((
      200,
      {
        'desktops': [
          {
            'id': 'pve-149',
            'name': 'TESTER',
            'kind': 'vm',
            'description': '',
            'os': 'Windows',
            'status': 'ready',
            'canConnect': true,
            'host': {'connected': true, 'capabilities': capabilities},
          },
        ],
      },
    ))
    ..responses.addAll(replies);
  final api = HttpBrokerApi(
    origin: Uri.parse(_origin),
    client: client,
    requestRelativeMouse: true,
  );
  await api.desktops('fixture');
  final connection = await api.connect('fixture', 'pve-149');
  return (
    [
      for (final item in client.requests.skip(1))
        jsonDecode(item.body.toString()) as Map,
    ],
    connection,
  );
}

/// The remote view of one session, its picture 1280 x 720 in a window of the
/// same size (one logical pixel is one pixel of it).
class _ViewRig {
  _ViewRig({this.hold = true, this.windowsLock = false});

  /// lock-stream-v1 granted: the Host says when its Windows is locked.
  final bool hold, windowsLock;
  final native = _Native();
  final socket = SessionSocket();
  final media = _Media();
  Duration now = Duration.zero;
  late final session = RemoteSession(
    connection: _connection(hold: hold, lock: windowsLock),
    token: 'fixture-only-token',
    media: media,
    dialer: (_, _) async => socket,
  );
  late TestGesture mouse;

  List<Map<String, dynamic>> get inputs =>
      socket.sent.where((event) => event['type'] == 'input').toList();
  List<bool> sent(String type) => [
    for (final event in socket.sent)
      if (event['type'] == type) event['on'] as bool,
  ];

  Future<void> settle(WidgetTester tester) async {
    for (var i = 0; i < 6; i++) {
      await tester.pump(Duration.zero);
    }
  }

  Future<void> wait(WidgetTester tester, Duration by) async {
    now += by;
    await tester.pump(by);
    await settle(tester);
  }

  Future<void> say(WidgetTester tester, Map<String, dynamic> message) async {
    socket.incoming.add(jsonEncode(message));
    await settle(tester);
  }

  Future<void> mount(WidgetTester tester) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1280, 720);
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    const window = MethodChannel('multitap/window');
    const events = MethodChannel('multitap/window/events');
    messenger.setMockMethodCallHandler(window, (_) async => false);
    messenger.setMockMethodCallHandler(events, (_) async => null);
    addTearDown(() {
      messenger.setMockMethodCallHandler(window, null);
      messenger.setMockMethodCallHandler(events, null);
    });
    await tester.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: machine(1),
          load: () async => session,
          windowActions: SessionWindowActions(closeWindow: () async {}),
          pointerElapsed: () => now,
          pointerMemory: SessionLauncherMemory(),
          sessionGuideEnabled: false,
          relativeMouseNative: native,
        ),
      ),
    );
    await tester.pump();
    await tester.pump();
    socket.incoming.add(jsonEncode({...startInfo, 'width': 1280, 'height': 720}));
    await tester.pump();
    await tester.pump();
    socket.incoming.add(packet());
    await tester.pump();
    await tester.pump();
    expect(session.frameReady, isTrue);
    socket.incoming.add(cursorPacket(shapeRecord(1)));
    socket.incoming.add(cursorPacket(stateRecord(true, 1)));
    await settle(tester);
    // The runner's answer about RDP arrives with the first statistics.
    await tester.pump(const Duration(seconds: 1));
    await settle(tester);
    mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: const Offset(640, 360));
    addTearDown(mouse.removePointer);
    await tester.pump();
  }

  /// The user's shortcut. It arrives from the runner only while the picture
  /// has the input, which a first click gives it.
  Future<void> lock(WidgetTester tester) async {
    await click(tester);
    native.emit('toggle');
    await settle(tester);
  }

  Future<void> click(WidgetTester tester, [Offset at = const Offset(640, 360)]) async {
    await mouse.moveTo(at);
    await mouse.down(at);
    await settle(tester);
    await mouse.up();
    await settle(tester);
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
  group('State machine', () {
    test('The lock holds the pointer in the picture, and positions go on', () async {
      final rig = _Rig();
      await rig.click();
      expect(rig.native.calls, ['hold']);
      expect(rig.native.pictures.single, _picture);
      expect(rig.control.engaged, isTrue);
      expect(rig.control.holding, isTrue);
      expect(rig.control.capturing, isFalse);
      expect(rig.control.usbPath, isFalse);
      expect(rig.control.pinnedEngaged, isFalse);
      // Asked of the Host before the runner has answered, then as it stays.
      expect(rig.changes, [(true, false, false), (true, false, false)]);
      expect(rig.notices, 1);
      rig.control.release();
      expect(rig.native.calls, ['hold', 'release']);
      expect(rig.changes.last, (false, false, false));
      expect(rig.control.word, isNull);
    });

    test('A Host without it holds the mouse as before', () async {
      final rig = _Rig(granted: false);
      await rig.click();
      expect(rig.native.calls, ['engage']);
      expect(rig.control.capturing, isTrue);
      expect(rig.control.composedEngaged, isTrue);
      expect(rig.control.holdsPointer, isFalse);
      // Words of the Host are nothing to it.
      rig.control.standing(_moves);
      await pumpEventQueue();
      expect(rig.native.calls, ['engage']);
    });

    test('Movement stops positions at once; places come back when the runner has them', () async {
      final rig = _Rig();
      await rig.click();
      rig.native.gateStands = true;
      rig.control.standing(_moves);
      expect(rig.control.capturing, isTrue, reason: 'before the runner answers');
      expect(rig.control.composedEngaged, isTrue);
      await pumpEventQueue();
      rig.native.standGates.single.complete(true);
      await pumpEventQueue();
      rig.control.standing(
        const PointerStanding(
          device: true,
          movement: false,
          at: Offset(.25, .75),
        ),
      );
      await pumpEventQueue();
      expect(rig.native.words.last.at, const Offset(.25, .75));
      expect(rig.control.capturing, isTrue, reason: 'the pointer is not there yet');
      rig.native.standGates.last.complete(true);
      await pumpEventQueue();
      expect(rig.control.capturing, isFalse);
      expect(rig.control.composedEngaged, isFalse);
      expect(rig.control.engaged, isTrue);
      expect(rig.native.calls, ['hold', 'movement', 'places']);
    });

    test('Words that cross: the last one stands', () async {
      final rig = _Rig();
      await rig.click();
      rig.native.gateStands = true;
      rig.control
        ..standing(_moves)
        ..standing(_places)
        ..standing(_moves);
      await pumpEventQueue();
      expect(rig.native.calls, ['hold', 'movement', 'places', 'movement']);
      for (final gate in rig.native.standGates) {
        gate.complete(true);
        await pumpEventQueue();
        expect(rig.control.capturing, isTrue);
      }
      rig.control
        ..standing(_places)
        ..standing(_moves)
        ..standing(_places);
      await pumpEventQueue();
      // Out of order too: an old answer changes nothing.
      rig.native.standGates[3].complete(true);
      rig.native.standGates[4].complete(true);
      await pumpEventQueue();
      expect(rig.control.capturing, isTrue);
      rig.native.standGates[5].complete(true);
      await pumpEventQueue();
      expect(rig.control.capturing, isFalse);
    });

    test('A word that comes before the runner has the mouse waits for it', () async {
      final rig = _Rig();
      rig.native.gate = Completer();
      await rig.click();
      rig.control.standing(_moves);
      await pumpEventQueue();
      expect(rig.native.calls, ['hold']);
      rig.native.gate!.complete(true);
      await pumpEventQueue();
      expect(rig.native.calls, ['hold', 'movement']);
      expect(rig.control.capturing, isTrue);
      // Refused: nothing is left of it.
      final refused = _Rig();
      refused.native.gate = Completer();
      await refused.click();
      refused.control.standing(_moves);
      refused.native.gate!.complete(false);
      await pumpEventQueue();
      expect(refused.native.calls, ['hold']);
      expect(refused.changes.last, (false, false, false));
    });

    test('The room of an application reaches the runner once, and the same word again nothing', () async {
      final rig = _Rig();
      await rig.click();
      rig.control
        ..standing(_places)
        ..standing(_places);
      await pumpEventQueue();
      expect(rig.native.calls, ['hold']);
      const room = Rect.fromLTRB(.25, .25, .75, .75);
      const small = PointerStanding(device: true, movement: false, room: room);
      rig.control
        ..standing(small)
        ..standing(small);
      await pumpEventQueue();
      expect(rig.native.calls, ['hold', 'places']);
      expect(rig.native.words.single.room, room);
      rig.control.standing(_places);
      await pumpEventQueue();
      expect(rig.native.words.last.room, PointerStanding.wholePicture);
    });

    test('The USB mouse coming or going is told to the view', () async {
      final rig = _Rig();
      await rig.click();
      final before = rig.changes.length;
      rig.control.standing(const PointerStanding(device: false, movement: false));
      expect(rig.changes.length, before + 1);
      expect(rig.control.word!.device, isFalse);
      rig.control.standing(_places);
      expect(rig.changes.length, before + 2);
      expect(rig.control.word!.device, isTrue);
      rig.control.standing(_places);
      expect(rig.changes.length, before + 2);
    });

    test('The runner letting go at a turn ends the lock until the next click', () async {
      for (final reports in [true, false]) {
        final rig = _Rig();
        await rig.click();
        rig.native.stands = false;
        rig.control.standing(_moves);
        if (reports) rig.native.emit('lost');
        await pumpEventQueue();
        expect(rig.control.holding, isFalse);
        expect(rig.control.capturing, isFalse);
        expect(rig.changes.last, (false, false, false));
        expect(rig.native.calls, ['hold', 'movement', if (!reports) 'release']);
        // A late word of the Host is nobody's.
        rig.control.standing(_places);
        await pumpEventQueue();
        expect(rig.native.calls.last, reports ? 'movement' : 'release');
        rig.native.stands = true;
        await rig.click();
        expect(rig.control.engaged, isTrue);
        expect(rig.control.capturing, isFalse, reason: 'every hold begins with places');
      }
    });

    test('Release, focus and the key end it from movement too', () async {
      for (final what in ['release', 'focus', 'toggle']) {
        final rig = _Rig();
        await rig.click();
        rig.control.standing(_moves);
        await pumpEventQueue();
        if (what == 'release') {
          rig.control.release();
        } else {
          rig.native.emit(what);
        }
        await pumpEventQueue();
        expect(rig.control.holding, isFalse, reason: what);
        expect(rig.changes.last, (false, false, false), reason: what);
      }
    });

    test('A resize lets go for a moment and the hold comes back, from places', () async {
      final rig = _Rig();
      await rig.click();
      rig.control.standing(_moves);
      await pumpEventQueue();
      rig.update(owned: false, paused: true);
      expect(rig.control.holding, isFalse);
      rig.update();
      await pumpEventQueue();
      expect(rig.control.engaged, isTrue);
      expect(rig.control.capturing, isFalse);
      expect(rig.native.calls, ['hold', 'movement', 'release', 'hold']);
    });

    test('The picture moving moves the hold with it', () async {
      final rig = _Rig();
      await rig.click();
      rig.control.pictureMoved();
      await pumpEventQueue();
      expect(rig.native.calls, ['hold'], reason: 'it did not move');
      rig.area = const Rect.fromLTWH(0, 0, 800, 450);
      rig.control.pictureMoved();
      await pumpEventQueue();
      expect(rig.native.calls, ['hold', 'places']);
      expect(rig.native.pictures.last, rig.area);
      // Parked for movement nothing is to do; the turn back uses the new one.
      rig.control.standing(_moves);
      await pumpEventQueue();
      rig.area = const Rect.fromLTWH(0, 0, 1600, 900);
      rig.control.pictureMoved();
      await pumpEventQueue();
      expect(rig.native.calls, ['hold', 'places', 'movement']);
      rig.control.standing(_places);
      await pumpEventQueue();
      expect(rig.native.pictures.last, const Rect.fromLTWH(0, 0, 1600, 900));
    });

    test('Without a picture nothing is held', () async {
      final rig = _Rig()..area = null;
      await rig.click();
      expect(rig.native.calls, isEmpty);
      expect(rig.control.holding, isFalse);
    });

    testWidgets('A desktop without a cursor of its own: this PC\'s arrow, but none for a game that hides its cursor', (
      tester,
    ) async {
      final rig = _Rig()..update(hidden: true);
      expect(rig.control.localPointerNeeded, isTrue);
      rig.control.pressed();
      await tester.pump();
      expect(rig.control.engaged, isTrue);
      expect(rig.control.localPointerNeeded, isFalse, reason: 'a game would say so in a moment');
      await tester.pump(const Duration(milliseconds: 99));
      expect(rig.control.localPointerNeeded, isFalse);
      final before = rig.changes.length;
      await tester.pump(const Duration(milliseconds: 1));
      expect(rig.control.localPointerNeeded, isTrue);
      expect(rig.changes.length, before + 1, reason: 'the view is told');
      rig.update();
      expect(rig.control.localPointerNeeded, isFalse, reason: 'the desktop shows one again');
      // A game hides it: movement comes within the time, and no arrow at all.
      rig.update(hidden: true);
      await tester.pump(const Duration(milliseconds: 40));
      rig.control.standing(_moves);
      await tester.pump(const Duration(seconds: 1));
      expect(rig.control.localPointerNeeded, isFalse);
      rig.control.standing(_places);
      rig.update();
      await tester.pump(const Duration(seconds: 1));
      expect(rig.control.localPointerNeeded, isFalse);
      // The end of the hold leaves no timer and nothing of this.
      rig.update(hidden: true);
      rig.control.release();
      expect(rig.control.localPointerNeeded, isTrue, reason: 'as without the lock');
      await tester.pump(const Duration(seconds: 1));
      rig.control.dispose();
    });
  });

  group('Runner channel', () {
    TestWidgetsFlutterBinding.ensureInitialized();
    const channel = MethodChannel('multitap/relative-mouse');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    tearDown(() => messenger.setMockMethodCallHandler(channel, null));

    test('hold and stand carry the picture and the word; only movement is native activity', () async {
      final calls = <MethodCall>[];
      Object? answer = true;
      messenger.setMockMethodCallHandler(channel, (call) async {
        calls.add(call);
        return answer;
      });
      final native = ChannelRelativeMouse()..listen((_) {});
      addTearDown(native.dispose);
      expect(await native.hold(_picture), isTrue);
      expect(calls.single.method, 'hold');
      const area = {'left': 10.0, 'top': 20.0, 'width': 640.0, 'height': 360.0};
      expect(calls.single.arguments, area);
      expect(SessionHumanSource.nativeRelativePointer, isFalse);
      expect(await native.stand(_picture, _moves), isTrue);
      expect(calls.last.arguments['movement'], isTrue);
      expect(SessionHumanSource.nativeRelativePointer, isTrue);
      const back = PointerStanding(
        device: true,
        movement: false,
        at: Offset(.25, .5),
        room: Rect.fromLTRB(.1, .2, .8, .9),
      );
      expect(await native.stand(_picture, back), isTrue);
      expect(calls.last.method, 'stand');
      expect(calls.last.arguments, {
        ...area,
        'movement': false,
        'x': .25,
        'y': .5,
        'roomLeft': .1,
        'roomTop': .2,
        'roomRight': .8,
        'roomBottom': .9,
      });
      expect(SessionHumanSource.nativeRelativePointer, isFalse);
      // Refused, or a runner that does not know it.
      answer = false;
      expect(await native.stand(_picture, _moves), isFalse);
      expect(SessionHumanSource.nativeRelativePointer, isFalse);
      messenger.setMockMethodCallHandler(channel, null);
      expect(await native.hold(_picture), isFalse);
    });
  });

  group('Connect', () {
    test('Advertised only with the cursor and movement it stands on', () {
      expect(pointerHoldAdvertised(_capable), isTrue);
      for (final missing in ['cursorProtocol', 'relativeMouseProtocol', 'pointerHoldProtocol']) {
        expect(pointerHoldAdvertised({..._capable}..remove(missing)), isFalse, reason: missing);
      }
      expect(pointerHoldAdvertised({..._capable, 'pointerHoldProtocol': 'pointer-hold-v2'}), isFalse);
      expect(pointerHoldAdvertised(null), isFalse);
    });

    test('Asked where advertised; older peers never see it', () async {
      final asked = await _connect(_capable, [(200, _grant(_granted))]);
      expect(asked.$1.single['pointerHoldProtocol'], 'pointer-hold-v1');
      expect(asked.$2.pointerHold, isTrue);
      final older = await _connect({..._capable}..remove('pointerHoldProtocol'), [
        (200, _grant({..._granted}..remove('pointerHoldProtocol'))),
      ]);
      expect(older.$1.single.containsKey('pointerHoldProtocol'), isFalse);
      expect(older.$2.pointerHold, isFalse);
      // Not granted: the lock as before.
      final refused = await _connect(_capable, [
        (200, _grant({..._granted}..remove('pointerHoldProtocol'))),
      ]);
      expect(refused.$2.pointerHold, isFalse);
      // A Broker that does not know the field is asked once more without it.
      final retried = await _connect(_capable, [
        (400, {'error': {'code': 'unexpected_field', 'message': ''}}),
        (200, _grant()),
      ]);
      expect(retried.$1.first.containsKey('pointerHoldProtocol'), isTrue);
      expect(retried.$1.last.containsKey('pointerHoldProtocol'), isFalse);
      expect(retried.$2.pointerHold, isFalse);
    });

    test('A grant is accepted only when requested, exact and with what it stands on', () {
      BrokerConnection parse(Map<String, Object> data, {bool requested = true}) =>
          BrokerConnection.fromJson(
            _grant(data),
            Uri.parse(_origin),
            requestedOptions: const StreamOptions(),
            requestedCursor: true,
            requestedRelativeMouse: true,
            requestedCursorCompose: true,
            requestedPointerHold: requested,
          );
      expect(parse(_granted).pointerHold, isTrue);
      expect(parse({..._granted}..remove('pointerHoldProtocol')).pointerHold, isFalse);
      for (final bad in <Map<String, Object>>[
        {..._granted, 'pointerHoldProtocol': 'pointer-hold-v2'},
        {..._granted, 'pointerHoldProtocol': true},
        {..._granted}..remove('relativeMouseProtocol'),
      ]) {
        expect(() => parse(bad), throwsA(isA<BrokerException>()), reason: '$bad');
      }
      expect(() => parse(_granted, requested: false), throwsA(isA<BrokerException>()));
    });
  });

  group('Session', () {
    test('Words are read exactly', () {
      final word = PointerStanding.parse(
        _held(movement: true, x: .25, y: 1, left: .1, right: .9),
      )!;
      expect(word.device, isTrue);
      expect(word.movement, isTrue);
      expect(word.at, const Offset(.25, 1));
      expect(word.room, const Rect.fromLTRB(.1, 0, .9, 1));
      expect(PointerStanding.parse({..._held(), 'x': 0, 'y': 1}), isNotNull);
      for (final bad in <Map<String, dynamic>>[
        {..._held(), 'sessionId': 'hold-session'},
        {..._held()}..remove('y'),
        {..._held(), 'device': 1},
        {..._held(), 'x': '0.5'},
        {..._held(), 'x': 1.01},
        {..._held(), 'x': double.nan},
        _held(left: .5, right: .5),
        _held(top: .6, bottom: .5),
      ]) {
        expect(PointerStanding.parse(bad), isNull, reason: '$bad');
      }
    });

    test('The session asks and stops once each, only with the grant, and hands every word on', () async {
      for (final (hold, compose) in [(true, true), (true, false), (false, true)]) {
        final granted = hold && compose;
        final socket = SessionSocket(), media = _Media();
        final session = RemoteSession(
          connection: _connection(hold: hold, compose: compose),
          token: 'fixture',
          media: media,
          dialer: (_, _) async => socket,
        );
        final words = <PointerStanding>[];
        session.onPointerStanding = words.add;
        unawaited(session.start());
        await flush();
        expect(session.pointerHold, granted);
        socket.incoming.add(jsonEncode(_held()));
        await flush();
        expect(words, isEmpty, reason: 'nobody holds it');
        expect(session.holdPointer(true), granted);
        expect(session.holdPointer(true), granted);
        socket.incoming.add(jsonEncode(_held()));
        socket.incoming.add(jsonEncode(_held()));
        await flush();
        expect(words.length, granted ? 2 : 0);
        expect(session.holdPointer(false), granted);
        socket.incoming.add(jsonEncode(_held(movement: true)));
        await flush();
        expect(words.length, granted ? 2 : 0);
        expect(
          [for (final event in socket.sent) if (event['type'] == 'pointer.hold') event],
          granted
              ? [
                  {'type': 'pointer.hold', 'on': true},
                  {'type': 'pointer.hold', 'on': false},
                ]
              : isEmpty,
        );
        expect(session.closed, isFalse);
        await session.close();
        await media.events.close();
      }
    });
  });

  group('A place of the picture', () {
    test('Every pixel of a picture of the desktop\'s size is that pixel', () {
      for (final (side, ratio) in [(1280, 1.0), (1920, 1.5), (3840, 1.75), (2560, 1.25), (1366, 1.0)]) {
        final extent = side / ratio;
        for (var pixel = 0; pixel < side; pixel++) {
          final share = pictureShare(pixel / ratio, extent, ratio);
          expect((share * (side - 1)).round(), pixel);
          // Six decimals on the wire of a word are enough for it as well.
          expect((double.parse(share.toStringAsFixed(6)) * (side - 1)).round(), pixel);
        }
      }
      // A picture shown smaller or larger, letterboxed so that it begins inside
      // a pixel: its first and last whole pixel are the desktop's.
      for (final (extent, ratio) in [(1528.889, 1.0), (1528.111, 1.0), (1000.5, 1.0), (1222.2, 1.25), (873.4, 1.75), (2500.0, 1.5)]) {
        for (final offset in [0.0, .2, .35, .5, .5555, .7, .999]) {
          final first = offset.ceilToDouble(), end = (offset + extent * ratio + 1e-6).floorToDouble() - 1;
          expect(pictureShare((first - offset) / ratio, extent, ratio), 0, reason: '$extent $ratio $offset');
          expect(pictureShare((end - offset) / ratio, extent, ratio), 1, reason: '$extent $ratio $offset');
          var before = -1.0;
          for (var pixel = first; pixel <= end; pixel++) {
            final share = pictureShare((pixel - offset) / ratio, extent, ratio);
            expect(share, greaterThan(before));
            before = share;
          }
        }
      }
      expect(pictureShare(0, 100, 1), 0);
      expect(pictureShare(99, 100, 1), 1);
      expect(pictureShare(-5, 100, 1), 0);
      expect(pictureShare(500, 100, 1), 1);
      expect(pictureShare(0, 1, 1), 0);
      expect(pictureShare(0, 0, 1), 0);
    });
  });

  group('Picture', () {
    testWidgets('Locked, the pointer goes on as it was: places, clicks and the wheel, and the Host has it', (
      tester,
    ) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      expect(rig.sent('pointer.hold'), isEmpty);
      await rig.lock(tester);
      expect(rig.native.calls, contains('hold'));
      expect(rig.native.calls, isNot(contains('engage')));
      expect(rig.native.pictures.last, const Rect.fromLTWH(0, 0, 1280, 720));
      expect(rig.sent('pointer.hold'), [true]);
      expect(rig.sent('cursor.compose'), isEmpty, reason: 'the cursor is this PC\'s');
      expect(rig.sent('cursor.echo'), isEmpty);
      rig.socket.sent.clear();
      await rig.wait(tester, const Duration(milliseconds: 10));
      await rig.mouse.moveTo(const Offset(1279, 719));
      await rig.settle(tester);
      expect(rig.inputs.last, {'type': 'input', 'event': 'move', 'x': 1.0, 'y': 1.0});
      await rig.click(tester, const Offset(0, 0));
      final buttons = rig.inputs.where((event) => event['event'] == 'button').toList();
      expect(buttons, [
        {'type': 'input', 'event': 'button', 'button': 'left', 'down': true, 'x': 0.0, 'y': 0.0},
        {'type': 'input', 'event': 'button', 'button': 'left', 'down': false, 'x': 0.0, 'y': 0.0},
      ]);
      await tester.sendEventToBinding(
        const PointerScrollEvent(
          position: Offset(0, 0),
          scrollDelta: Offset(0, 40),
          kind: PointerDeviceKind.mouse,
        ),
      );
      await rig.settle(tester);
      expect(rig.inputs.last['event'], 'wheel');
      expect(rig.inputs.last['x'], 0.0);
      // The bar keeps out of the way, as under every lock.
      expect(
        tester.widget<SessionToolbar>(find.byType(SessionToolbar)).pointerHeld,
        isTrue,
      );
      // The key gives it back.
      rig.native.emit('toggle');
      await rig.settle(tester);
      expect(rig.sent('pointer.hold'), [false]);
      expect(
        tester.widget<SessionToolbar>(find.byType(SessionToolbar)).pointerHeld,
        isFalse,
      );
      await rig.close(tester);
    });

    for (final (where, at) in const [('picture', Offset(640, 360)), ('bar', Offset(640, 6))]) {
      testWidgets('A finger on the $where ends the lock; a mouse does not', (tester) async {
        final rig = _ViewRig();
        await rig.mount(tester);
        await rig.lock(tester);
        await rig.click(tester, at);
        expect(rig.sent('pointer.hold'), [true]);
        rig.socket.sent.clear();
        final finger = await tester.createGesture(kind: PointerDeviceKind.touch);
        await finger.down(at);
        await rig.settle(tester);
        await finger.up();
        await rig.settle(tester);
        expect(rig.sent('pointer.hold'), [false]);
        expect(rig.native.calls.last, 'release');
        expect(
          tester.widget<SessionToolbar>(find.byType(SessionToolbar)).pointerHeld,
          isFalse,
          reason: 'the bar is there for the next one',
        );
        await rig.close(tester);
      });
    }

    testWidgets('Under the lock a click on the badge over the picture is the desktop\'s', (tester) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      final centre = tester.getCenter(find.byKey(const Key('viewport-status')));
      final badge = Offset(centre.dx.floorToDouble(), centre.dy.floorToDouble());
      await rig.lock(tester);
      await rig.wait(tester, const Duration(milliseconds: 10));
      rig.socket.sent.clear();
      await rig.click(tester, badge);
      expect(
        [
          for (final event in rig.inputs)
            if (event['event'] == 'button') (event['down'], ((event['x'] as double) * 1279).round()),
        ],
        [(true, badge.dx.round()), (false, badge.dx.round())],
      );
      expect(rig.sent('pointer.hold'), isEmpty);
      await rig.close(tester);
    });

    testWidgets('The click that takes the mouse is the USB mouse\'s too', (tester) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      await rig.lock(tester);
      // Another window took the focus, and the user comes back with a click.
      rig.native.emit('focus');
      await rig.settle(tester);
      rig.socket.sent.clear();
      await rig.mouse.down(const Offset(640, 360));
      await rig.settle(tester);
      final kinds = [
        for (final event in rig.socket.sent)
          if (event['type'] == 'pointer.hold')
            'hold'
          else if (event['event'] == 'button')
            'button',
      ];
      expect(kinds, ['hold', 'button']);
      await rig.mouse.up();
      await rig.settle(tester);
      expect(rig.inputs.where((event) => event['event'] == 'button').length, 2);
      await rig.close(tester);
    });

    testWidgets('While a game takes movement no place is sent and the cursor is in the video', (
      tester,
    ) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      await rig.lock(tester);
      await rig.say(tester, _held(movement: true));
      expect(rig.native.calls.last, 'movement');
      expect(rig.sent('cursor.compose'), [true]);
      rig.socket.sent.clear();
      await rig.wait(tester, const Duration(milliseconds: 10));
      await rig.mouse.moveTo(const Offset(100, 100));
      await rig.settle(tester);
      await rig.wait(tester, const Duration(milliseconds: 10));
      expect(rig.inputs, isEmpty);
      rig.media.events.add({'type': 'input', 'event': 'moveRelative', 'dx': 7, 'dy': -2});
      await rig.settle(tester);
      expect(rig.inputs.single, {'type': 'input', 'event': 'moveRelative', 'dx': 7, 'dy': -2});
      await rig.mouse.down(const Offset(100, 100));
      await rig.settle(tester);
      expect(rig.inputs.last, {'type': 'input', 'event': 'button', 'button': 'left', 'down': true});
      // The game's menu: places again, also with the button still down.
      await rig.say(tester, _held(x: .5, y: .5));
      expect(rig.native.calls.last, 'places');
      expect(rig.sent('cursor.compose'), [false]);
      await rig.mouse.up();
      await rig.settle(tester);
      expect(rig.inputs.last['event'], 'button');
      expect(rig.inputs.last['down'], isFalse);
      expect(rig.inputs.last.containsKey('x'), isTrue);
      await rig.close(tester);
    });

    testWidgets('What some games ignore is said only when the USB mouse has not come', (
      tester,
    ) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      await rig.lock(tester);
      await rig.say(tester, _held(device: false));
      await rig.wait(tester, const Duration(seconds: 3));
      expect(find.text(_injectedNotice), findsNothing, reason: 'Windows is still starting it');
      await rig.say(tester, _held());
      await rig.wait(tester, const Duration(seconds: 4));
      expect(find.text(_injectedNotice), findsNothing);
      await rig.close(tester);
    });

    testWidgets('Without the USB mouse it is said once', (tester) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      await rig.lock(tester);
      await rig.say(tester, _held(device: false));
      await rig.wait(tester, const Duration(seconds: 7));
      expect(find.text(_injectedNotice), findsOneWidget);
      await rig.wait(tester, const Duration(seconds: 5));
      rig.native.emit('toggle');
      await rig.settle(tester);
      rig.native.emit('toggle');
      await rig.settle(tester);
      await rig.wait(tester, const Duration(seconds: 7));
      expect(find.text(_injectedNotice), findsNothing);
      await rig.close(tester);
    });

    testWidgets('The settings row says which way the mouse goes', (tester) async {
      final rig = _ViewRig();
      await rig.mount(tester);
      await rig.lock(tester);
      SessionToolbar bar() => tester.widget<SessionToolbar>(find.byType(SessionToolbar));
      expect(bar().gameMouse, isTrue);
      expect(bar().gameMouseUsb, isFalse);
      await rig.say(tester, _held());
      expect(bar().gameMouseUsb, isTrue);
      await rig.say(tester, _held(device: false));
      expect(bar().gameMouseUsb, isFalse);
      expect(find.byType(SessionSettingsPanel), findsNothing);
      await rig.close(tester);
    });

    for (final hold in [true, false]) {
      testWidgets('While Windows is locked the mouse is free and sends places; the option stays, and a click takes '
          'the mouse again after it (pointer-hold-v1: $hold)', (tester) async {
        final rig = _ViewRig(hold: hold, windowsLock: true);
        SessionToolbar bar() => tester.widget<SessionToolbar>(find.byType(SessionToolbar));
        Map<String, dynamic> word(String state) => {
          'type': 'stream.lock',
          'sessionId': 'hold-session',
          'state': state,
        };
        int takes() => rig.native.calls.where((call) => call == 'hold' || call == 'engage').length;
        await rig.mount(tester);
        await rig.lock(tester);
        if (hold) await rig.say(tester, _held(movement: true));
        expect(takes(), 1);
        expect(bar().pointerHeld, isTrue);
        rig.socket.sent.clear();
        // Windows locks in the middle of a game.
        await rig.say(tester, word('locked'));
        expect(rig.native.calls.last, 'release');
        expect(bar().pointerHeld, isFalse);
        expect(bar().gameMouse, isTrue, reason: 'the option of the person');
        rig.media.events.add({'type': 'input', 'event': 'moveRelative', 'dx': 7, 'dy': -2});
        await rig.wait(tester, const Duration(milliseconds: 10));
        expect(rig.inputs.where((event) => event['event'] == 'moveRelative'), isEmpty);
        // The sign-in field is clicked with the PC's own pointer.
        rig.socket.sent.clear();
        await rig.click(tester, const Offset(0, 0));
        expect(takes(), 1);
        expect(
          [
            for (final event in rig.inputs)
              if (event['event'] == 'button') (event['down'], event['x'], event['y']),
          ],
          [(true, 0.0, 0.0), (false, 0.0, 0.0)],
        );
        // Until its screens are back.
        await rig.say(tester, word('unlocked'));
        await rig.click(tester);
        expect(takes(), 1);
        await rig.say(tester, word('ready'));
        await rig.click(tester);
        expect(takes(), 2);
        expect(bar().pointerHeld, isTrue);
        await rig.close(tester);
      });
    }

    testWidgets('A Host without it: the lock of before', (tester) async {
      final rig = _ViewRig(hold: false);
      await rig.mount(tester);
      await rig.lock(tester);
      expect(rig.native.calls, contains('engage'));
      expect(rig.native.calls, isNot(contains('hold')));
      expect(rig.sent('pointer.hold'), isEmpty);
      expect(rig.sent('cursor.compose'), [true]);
      await rig.close(tester);
    });
  });
}
