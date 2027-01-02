// edge-grab-v1 on the client: the exact words, the Host's line, the broker
// grant (only after a request and with touch-input-v1), the connect request
// only toward an advertising inventory, and the session's gate. No device,
// Host or OS input.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/widgets.dart' show Offset, Size;
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/edge_grab.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_stats_report.dart';
import 'package:multitap_client/data/touch_input.dart';
import 'package:multitap_client/models/stream_options.dart';

import 'power_api_test.dart' show ApiClient;
import 'remote_session_test.dart'
    show SessionSocket, SessionMedia, flush, info, packet;

const _origin = 'https://fixture.invalid';
const _both = {
  'touchInputProtocol': 'touch-input-v1',
  'edgeGrabProtocol': 'edge-grab-v1',
};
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
Map<String, dynamic> _connected([Map<String, Object> granted = const {}]) => {
  'sessionId': 'edge-session',
  'webSocketUrl': 'wss://fixture.invalid/api/v1/sessions/edge-session',
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  ...granted,
};
Map<String, dynamic> _line([Map<String, Object?> other = const {}]) => {
  'type': 'edge.line',
  'id': 7,
  'x': 0.25,
  'y': 0.5,
  'left': 0.25,
  'top': 0.1,
  'right': 0.25,
  'bottom': 0.9,
  ...other,
};

void main() {
  test('the two words: exact wire shape, bounds and validation', () {
    expect(edgeAskMessage(7, const Offset(.25, .5), const Size(.02, .03)), {
      'type': 'input',
      'event': 'edge',
      'id': 7,
      'x': .25,
      'y': .5,
      'w': .02,
      'h': .03,
    });
    expect(edgeTakeMessage(7), {
      'type': 'input',
      'event': 'edgeTake',
      'id': 7,
    });
    // A picture smaller than the finger's reach: all of it.
    expect(edgeAskMessage(0, Offset.zero, const Size(3, 2))!['w'], 1.0);
    for (final (id, point, reach) in [
      (-1, const Offset(.5, .5), const Size(.1, .1)),
      (touchInputMaxId + 1, const Offset(.5, .5), const Size(.1, .1)),
      (1, const Offset(1.1, .5), const Size(.1, .1)),
      (1, const Offset(.5, double.nan), const Size(.1, .1)),
      (1, const Offset(.5, .5), const Size(0, .1)),
      (1, const Offset(.5, .5), const Size(.1, -1)),
    ]) {
      expect(edgeAskMessage(id, point, reach), isNull, reason: '$id $point');
    }
    final ask = edgeAskMessage(1, const Offset(.5, .5), const Size(.1, .1))!;
    expect(validEdgeInputMessage(ask), isTrue);
    expect(validEdgeInputMessage(edgeTakeMessage(1)), isTrue);
    for (final bad in <Map<String, dynamic>>[
      {...ask, 'sample': 1},
      {...ask, 'track': '0'},
      {...ask}..remove('h'),
      {...ask, 'x': '0.5'},
      {...ask, 'event': 'touch'},
      {...edgeTakeMessage(1), 'x': .5},
      {...edgeTakeMessage(1), 'id': 1.5},
      {...edgeTakeMessage(1), 'type': 'edge'},
    ]) {
      expect(validEdgeInputMessage(bad), isFalse, reason: '$bad');
    }
    // Diagnostics carry counts only.
    expect(
      streamStatsFields.containsAll([
        'edgeAsked',
        'edgeLines',
        'edgeLit',
        'edgeTaken',
        'edgePassed',
        'edgeMs',
      ]),
      isTrue,
    );
  });

  test('a line as the Host names it', () {
    final upright = RemoteEdgeLine.parse(_line())!;
    expect(upright.way, RemoteEdgeWay.upright);
    expect((upright.id, upright.at), (7, const Offset(.25, .5)));
    expect((upright.from, upright.to), (
      const Offset(.25, .1),
      const Offset(.25, .9),
    ));
    expect(
      RemoteEdgeLine.parse(
        _line({'left': 0, 'right': 1, 'top': .5, 'bottom': .5}),
      )!.way,
      RemoteEdgeWay.level,
    );
    final corner = RemoteEdgeLine.parse(
      _line({'x': .8, 'y': .9, 'left': .2, 'right': .8}),
    )!;
    expect((corner.way, corner.at), (
      RemoteEdgeWay.corner,
      const Offset(.8, .9),
    ));
    for (final bad in <Map<String, Object?>>[
      {'id': -1},
      {'id': '7'},
      {'x': .3},
      {'y': .95},
      {'left': -.1},
      {'bottom': 1.1},
      {'bottom': null},
      {'top': .5, 'bottom': .5},
      {'sessionId': 'edge-session'},
      {'type': 'edge'},
    ]) {
      expect(RemoteEdgeLine.parse(_line(bad)), isNull, reason: '$bad');
    }
  });

  test('the broker grant is exact and only follows a request', () {
    final origin = Uri.parse(_origin);
    BrokerConnection read(
      Map<String, dynamic> data, {
      bool touch = true,
      bool edges = true,
    }) => BrokerConnection.fromJson(
      data,
      origin,
      requestedTouchInput: touch,
      requestedEdgeGrab: edges,
    );
    expect(read(_connected(_both)).edgeGrab, isTrue);
    expect(
      read(_connected({'touchInputProtocol': 'touch-input-v1'})).edgeGrab,
      isFalse,
      reason: 'an older Host: a finger is what it was',
    );
    for (final (data, edges) in [
      (_connected(_both), false),
      (_connected({..._both, 'edgeGrabProtocol': 'edge-grab-v2'}), true),
      // Lines are about fingers.
      (_connected({'edgeGrabProtocol': 'edge-grab-v1'}), true),
    ]) {
      expect(
        () => read(data, edges: edges),
        throwsA(isA<BrokerException>()),
        reason: '$data',
      );
    }
    expect(BrokerDesktop.fromJson(_desktop(_both)).edgeGrab, isTrue);
    expect(BrokerDesktop.fromJson(_desktop({})).edgeGrab, isFalse);
  });

  test('HTTP: asked only with touch, and of an advertising inventory', () async {
    Future<(Map, BrokerConnection)> run(
      Map<String, Object> caps,
      Map<String, dynamic> reply, {
      bool touch = true,
      bool edges = true,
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
        requestTouchInput: touch,
        requestEdgeGrab: edges,
      );
      await api.desktops('fixture');
      final connection = await api.connect('fixture', 'pve-149');
      return (
        jsonDecode(client.requests.last.body.toString()) as Map,
        connection,
      );
    }

    const released = {'service': true, 'streaming': true};
    final older = await run({
      ...released,
      'touchInputProtocol': 'touch-input-v1',
    }, _connected({'touchInputProtocol': 'touch-input-v1'}));
    expect(older.$1.containsKey('edgeGrabProtocol'), isFalse);
    expect(older.$2.edgeGrab, isFalse);
    final capable = await run({...released, ..._both}, _connected(_both));
    expect(capable.$1['edgeGrabProtocol'], 'edge-grab-v1');
    expect(capable.$2.edgeGrab, isTrue);
    for (final (touch, edges) in [(false, true), (true, false)]) {
      final other = await run(
        {...released, ..._both},
        _connected({if (touch) 'touchInputProtocol': 'touch-input-v1'}),
        touch: touch,
        edges: edges,
      );
      expect(other.$1.containsKey('edgeGrabProtocol'), isFalse);
      expect(other.$2.edgeGrab, isFalse);
    }
    // A released broker's preflight refusal: retried without the field.
    final client = ApiClient()
      ..responses.add((
        200,
        {
          'desktops': [
            _desktop({...released, ..._both}),
          ],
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
      requestTouchInput: true,
      requestEdgeGrab: true,
    );
    await api.desktops('fixture');
    final retried = await api.connect('fixture', 'pve-149');
    final body = jsonDecode(client.requests.last.body.toString()) as Map;
    expect(body.containsKey('edgeGrabProtocol'), isFalse);
    expect(retried.edgeGrab, isFalse);
  });

  group('session', () {
    Future<(RemoteSession, SessionSocket, SessionMedia)> open(
      Map<String, Object> granted,
    ) async {
      final socket = SessionSocket(), media = SessionMedia();
      final session = RemoteSession(
        connection: BrokerConnection.fromJson(
          _connected(granted),
          Uri.parse(_origin),
          requestedTouchInput: true,
          requestedEdgeGrab: true,
        ),
        token: 'not-persisted',
        media: media,
        dialer: (_, _) async => socket,
      );
      unawaited(session.start());
      await flush();
      return (session, socket, media);
    }

    List<Object?> events(SessionSocket socket) => [
      for (final m in socket.sent)
        if (m['type'] == 'input') m['event'],
    ];

    test('the words go out among the touch frames, in order', () async {
      final (session, socket, media) = await open(_both);
      bool ask() => session.askEdge(7, const Offset(.3, .5), const Size(.02, .03));
      bool touch(RemoteTouchPhase phase, double x) => session.sendTouch([
        RemoteTouchContact(id: 7, phase: phase, x: x, y: .5),
      ]);
      expect(session.edgeGrab, isTrue);
      expect(ask(), isFalse, reason: 'no picture yet');
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(packet());
      await flush();
      expect(ask(), isFalse, reason: 'not captured');
      await session.capture(true);
      final lines = <RemoteEdgeLine>[];
      session.onEdgeLine = lines.add;
      expect(touch(RemoteTouchPhase.down, .3), isTrue);
      expect(ask(), isTrue);
      socket.incoming.add(jsonEncode(_line()));
      await flush();
      expect(lines.single.at, const Offset(.25, .5));
      expect(session.takeEdge(7), isTrue);
      expect(touch(RemoteTouchPhase.move, .4), isTrue);
      expect(touch(RemoteTouchPhase.up, .4), isTrue);
      expect(events(socket), ['touch', 'edge', 'edgeTake', 'touch', 'touch']);
      await session.capture(false);
      expect(ask(), isFalse);
      expect(session.takeEdge(7), isFalse);
      await session.close();
      expect(ask(), isFalse);
      await media.events.close();
    });

    test('an ungranted session never asks, and hears of no line', () async {
      final (session, socket, media) = await open(const {
        'touchInputProtocol': 'touch-input-v1',
      });
      socket.incoming.add(jsonEncode(info));
      await flush();
      socket.incoming.add(packet());
      await flush();
      await session.capture(true);
      final lines = <RemoteEdgeLine>[];
      session.onEdgeLine = lines.add;
      expect(session.edgeGrab, isFalse);
      expect(
        session.askEdge(7, const Offset(.3, .5), const Size(.1, .1)),
        isFalse,
      );
      expect(session.takeEdge(7), isFalse);
      // Nor by the raw way.
      session.input(edgeTakeMessage(7));
      socket.incoming.add(jsonEncode(_line()));
      await flush();
      expect(lines, isEmpty);
      expect(events(socket), isEmpty);
      await session.close();
      await media.events.close();
    });
  });
}
