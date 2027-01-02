// pen-input-v1 on the client: frame validation and the exact wire shape, the
// tilt as Windows names it, the broker grant (only after a request, ordinary
// stream sessions only), the connect request only toward an advertising
// inventory, and the session's gate for pen frames. No device, Host or OS
// input.
import 'dart:async';
import 'dart:convert';
import 'dart:math' as math;

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/pen_input.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_stats_report.dart';
import 'package:multitap_client/models/stream_options.dart';

import 'power_api_test.dart' show ApiClient;
import 'remote_session_test.dart'
    show SessionSocket, SessionMedia, flush, info, packet;

const _origin = 'https://fixture.invalid';
Map<String, dynamic> _desktop(Map<String, Object> capabilities) => {
  'id': 'pve-149',
  'name': 'TESTER',
  'kind': 'vm',
  'description': '',
  'os': 'Windows',
  'status': 'ready',
  'canConnect': true,
  'host': {'connected': true, 'capabilities': capabilities},
};
Map<String, dynamic> _connected({bool granted = false, bool touch = false}) => {
  'sessionId': 'pen-session',
  'webSocketUrl': 'wss://fixture.invalid/api/v1/sessions/pen-session',
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  if (granted) 'penInputProtocol': 'pen-input-v1',
  if (touch) 'touchInputProtocol': 'touch-input-v1',
};
Map<String, dynamic> _pen(
  RemotePenPhase phase, [
  double x = 0.5,
  double y = 0.5,
]) => penInputMessage(RemotePenFrame(phase: phase, x: x, y: y))!;

void main() {
  test('frames: exact wire shape, bounds and validation', () {
    expect(
      penInputMessage(
        const RemotePenFrame(
          phase: RemotePenPhase.down,
          x: 0.25,
          y: 0.5,
          pressure: 0.6,
          tiltX: -12.5,
          tiltY: 30,
          barrel: true,
          eraser: true,
        ),
      ),
      {
        'type': 'input',
        'event': 'pen',
        'phase': 'down',
        'x': 0.25,
        'y': 0.5,
        'pressure': 0.6,
        'tiltX': -12.5,
        'tiltY': 30.0,
        'barrel': true,
        'eraser': true,
      },
    );
    // What is not there is not sent: a plain frame has five fields.
    expect(_pen(RemotePenPhase.hover, 0, 1), {
      'type': 'input',
      'event': 'pen',
      'phase': 'hover',
      'x': 0.0,
      'y': 1.0,
    });
    for (final phase in RemotePenPhase.values) {
      final message = _pen(phase);
      expect(message['phase'], phase.name);
      expect(validPenInputMessage(message), isTrue);
    }
    expect(RemotePenPhase.values.map((phase) => phase.name), [
      'hover',
      'down',
      'move',
      'up',
      'out',
      'cancel',
    ]);
    for (final bad in const [
      RemotePenFrame(phase: RemotePenPhase.down, x: -0.01, y: 0.5),
      RemotePenFrame(phase: RemotePenPhase.down, x: 0.5, y: 1.01),
      RemotePenFrame(phase: RemotePenPhase.down, x: double.nan, y: 0.5),
      RemotePenFrame(phase: RemotePenPhase.down, x: double.infinity, y: 0.5),
      RemotePenFrame(phase: RemotePenPhase.down, x: 0.5, y: 0.5, pressure: 1.5),
      RemotePenFrame(
        phase: RemotePenPhase.down,
        x: 0.5,
        y: 0.5,
        pressure: -0.1,
      ),
      RemotePenFrame(phase: RemotePenPhase.move, x: 0.5, y: 0.5, tiltX: 10),
      RemotePenFrame(phase: RemotePenPhase.move, x: 0.5, y: 0.5, tiltY: 10),
      RemotePenFrame(
        phase: RemotePenPhase.move,
        x: 0.5,
        y: 0.5,
        tiltX: 91,
        tiltY: 0,
      ),
      RemotePenFrame(
        phase: RemotePenPhase.move,
        x: 0.5,
        y: 0.5,
        tiltX: 0,
        tiltY: double.nan,
      ),
    ]) {
      expect(penInputMessage(bad), isNull, reason: '${bad.toJson()}');
    }
    // The last check before a frame leaves: exactly the relay's rule.
    for (final bad in <Map<String, dynamic>>[
      {..._pen(RemotePenPhase.down), 'sample': 1},
      {..._pen(RemotePenPhase.down), 'track': '0'},
      {..._pen(RemotePenPhase.down), 'phase': 'press'},
      {..._pen(RemotePenPhase.down), 'x': 2},
      {..._pen(RemotePenPhase.down), 'x': '0.5'},
      {..._pen(RemotePenPhase.down), 'pressure': 2},
      {..._pen(RemotePenPhase.down), 'tiltX': 10},
      {..._pen(RemotePenPhase.down), 'tiltX': 10, 'tiltY': 100},
      {..._pen(RemotePenPhase.down), 'barrel': 1},
      {..._pen(RemotePenPhase.down), 'eraser': 'true'},
      {..._pen(RemotePenPhase.down), 'event': 'move'},
      {'type': 'input', 'event': 'pen', 'phase': 'down', 'x': 0.5},
    ]) {
      expect(validPenInputMessage(bad), isFalse, reason: '$bad');
    }
    // Diagnostics carry counts only.
    expect(
      streamStatsFields.containsAll([
        'penInput',
        'penFrames',
        'penStrokes',
        'penButtonStrokes',
        'penButtonLate',
        'systemKeys',
        'boardKeys',
        'boardKeysLeft',
        'padTurn',
      ]),
      isTrue,
    );
  });

  test('the tilt is named as Windows names it', () {
    // Upright: no lean either way.
    expect(penTilt(0, 0), (x: 0.0, y: 0.0));
    ({double x, double y}) tilt(double degrees, double orientation) =>
        penTilt(degrees * math.pi / 180, orientation)!;
    // The tip points away from the user: the body leans towards the user.
    final towards = tilt(30, 0);
    expect(towards.x, closeTo(0, 1e-9));
    expect(towards.y, closeTo(30, 1e-9));
    // The tip points to the user: the body leans away.
    expect(tilt(30, math.pi).y, closeTo(-30, 1e-9));
    // The tip points to the right: the body leans to the left; and the
    // other way round.
    final left = tilt(45, math.pi / 2);
    expect(left.x, closeTo(-45, 1e-9));
    expect(left.y, closeTo(0, 1e-9));
    expect(tilt(45, -math.pi / 2).x, closeTo(45, 1e-9));
    // A right hand: the tip points up and to the left, the body leans to the
    // right and towards the user.
    final hand = tilt(40, -math.pi / 4);
    expect(hand.x, greaterThan(0));
    expect(hand.y, greaterThan(0));
    expect(hand.x, closeTo(hand.y, 1e-9));
    // Flat on the glass stays inside what Windows takes.
    final flat = tilt(90, 0.3);
    expect(flat.x, inInclusiveRange(-90.0, 90.0));
    expect(flat.y, inInclusiveRange(-90.0, 90.0));
    // What no pen gives.
    expect(penTilt(double.nan, 0), isNull);
    expect(penTilt(0.3, double.infinity), isNull);
    expect(penTilt(-0.1, 0), isNull);
    expect(penTilt(2, 0), isNull);
  });

  test('the broker grant is exact and only follows a request', () {
    final origin = Uri.parse(_origin);
    expect(
      BrokerConnection.fromJson(
        _connected(granted: true),
        origin,
        requestedPenInput: true,
      ).penInput,
      isTrue,
    );
    expect(BrokerConnection.fromJson(_connected(), origin).penInput, isFalse);
    expect(
      BrokerConnection.fromJson(
        _connected(),
        origin,
        requestedPenInput: true,
      ).penInput,
      isFalse,
      reason: 'requested from a released Host: the pen stays a mouse',
    );
    // Touch and the pen are granted apart.
    final touchOnly = BrokerConnection.fromJson(
      _connected(touch: true),
      origin,
      requestedTouchInput: true,
      requestedPenInput: true,
    );
    expect(touchOnly.touchInput, isTrue);
    expect(touchOnly.penInput, isFalse);
    for (final (data, requested) in [
      (_connected(granted: true), false),
      ({..._connected(), 'penInputProtocol': 'pen-input-v2'}, true),
      ({..._connected(), 'penInputProtocol': true}, true),
    ]) {
      expect(
        () => BrokerConnection.fromJson(
          data,
          origin,
          requestedPenInput: requested,
        ),
        throwsA(isA<BrokerException>()),
      );
    }
    expect(
      BrokerDesktop.fromJson(
        _desktop({'penInputProtocol': 'pen-input-v1'}),
      ).penInput,
      isTrue,
    );
    expect(BrokerDesktop.fromJson(_desktop({})).penInput, isFalse);
    expect(
      BrokerDesktop.fromJson(
        _desktop({'penInputProtocol': 'pen-input-v2'}),
      ).penInput,
      isFalse,
    );
    expect(
      BrokerDesktop.fromJson(
        _desktop({'touchInputProtocol': 'touch-input-v1'}),
      ).penInput,
      isFalse,
    );
  });

  test(
    'HTTP: requested only by a pen client from an advertising inventory',
    () async {
      Future<(Map, BrokerConnection)> run(
        Map<String, Object> caps,
        Map<String, dynamic> reply, {
        bool requestPen = true,
      }) async {
        final client = ApiClient()
          ..responses.add((
            200,
            {
              'desktops': [_desktop(caps)],
            },
          ))
          ..responses.add((200, reply));
        final api = HttpBrokerApi(
          origin: Uri.parse(_origin),
          client: client,
          requestPenInput: requestPen,
        );
        await api.desktops('fixture');
        final connection = await api.connect('fixture', 'pve-149');
        return (
          jsonDecode(client.requests.last.body.toString()) as Map,
          connection,
        );
      }

      const released = {'service': true, 'streaming': true};
      final legacy = await run(released, _connected());
      expect(legacy.$1.containsKey('penInputProtocol'), isFalse);
      expect(legacy.$2.penInput, isFalse);
      const capable = {...released, 'penInputProtocol': 'pen-input-v1'};
      final pen = await run(capable, _connected(granted: true));
      expect(pen.$1['penInputProtocol'], 'pen-input-v1');
      expect(pen.$2.penInput, isTrue);
      // A client that sends no pen (Windows) never asks, even toward a
      // capable Host.
      final none = await run(capable, _connected(), requestPen: false);
      expect(none.$1.containsKey('penInputProtocol'), isFalse);
      expect(none.$2.penInput, isFalse);
      // A released broker's preflight refusal: retried without the field.
      final client = ApiClient()
        ..responses.add((
          200,
          {
            'desktops': [_desktop(capable)],
          },
        ))
        ..responses.add((
          400,
          {
            'error': {'code': 'unexpected_field'},
          },
        ))
        ..responses.add((200, _connected()));
      final api = HttpBrokerApi(
        origin: Uri.parse(_origin),
        client: client,
        requestPenInput: true,
      );
      await api.desktops('fixture');
      final retried = await api.connect('fixture', 'pve-149');
      final body = jsonDecode(client.requests.last.body.toString()) as Map;
      expect(body.containsKey('penInputProtocol'), isFalse);
      expect(retried.penInput, isFalse);
    },
  );

  group('session', () {
    Future<(RemoteSession, SessionSocket, SessionMedia)> open({
      bool granted = true,
    }) async {
      final socket = SessionSocket(), media = SessionMedia();
      final session = RemoteSession(
        connection: BrokerConnection.fromJson(
          _connected(granted: granted),
          Uri.parse(_origin),
          requestedPenInput: granted,
        ),
        token: 'not-persisted',
        media: media,
        dialer: (_, _) async => socket,
      );
      unawaited(session.start());
      await flush();
      return (session, socket, media);
    }

    List<Map<String, dynamic>> pens(SessionSocket socket) =>
        socket.sent.where((m) => m['event'] == 'pen').toList();

    test('frames are sent only once input is accepted, in order', () async {
      final (session, socket, media) = await open();
      expect(session.penInput, isTrue);
      final down = _pen(RemotePenPhase.down, 0.25, 0.5);
      session.input(down);
      expect(pens(socket), isEmpty, reason: 'no picture yet');
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(packet());
      await flush();
      session.input(down);
      expect(pens(socket), isEmpty, reason: 'not captured');
      await session.capture(true);
      session.input(_pen(RemotePenPhase.hover, 0.2, 0.5));
      session.input(down);
      session.input(_pen(RemotePenPhase.move, 0.3, 0.5));
      // An invalid frame is never sent: the relay would end the session.
      session.input({...down, 'x': 2});
      session.input({...down, 'sample': 1});
      session.input({'type': 'input', 'event': 'move', 'x': 0.1, 'y': 0.1});
      session.input(_pen(RemotePenPhase.up, 0.3, 0.5));
      expect(pens(socket), [
        _pen(RemotePenPhase.hover, 0.2, 0.5),
        down,
        _pen(RemotePenPhase.move, 0.3, 0.5),
        _pen(RemotePenPhase.up, 0.3, 0.5),
      ]);
      expect(
        socket.sent[socket.sent.length - 2]['event'],
        'move',
        reason: 'kept in input order',
      );
      expect(
        pens(socket).every((m) => !m.containsKey('sample')),
        isTrue,
        reason: 'never sampled for latency',
      );
      // Capture loss resets remote input; nothing more is sent until retaken.
      await session.capture(false);
      expect(socket.sent.last['type'], 'input.reset');
      session.input(down);
      await session.close();
      session.input(down);
      expect(pens(socket), hasLength(4));
      await media.events.close();
    });

    test('an ungranted session never sends the pen', () async {
      final (session, socket, media) = await open(granted: false);
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(packet());
      await flush();
      await session.capture(true);
      expect(session.penInput, isFalse);
      session.input(_pen(RemotePenPhase.down));
      session.input(_pen(RemotePenPhase.hover));
      expect(pens(socket), isEmpty);
      // Its other input goes on.
      session.input({'type': 'input', 'event': 'move', 'x': 0.1, 'y': 0.1});
      expect(socket.sent.last['event'], 'move');
      await session.close();
      await media.events.close();
    });
  });
}
