// Real loopback sockets: what Dart's WebSocket reports when the relay closes
// the stream, against an end Dart makes itself. remote_session.dart refuses
// an automatic reconnect only for a refusal the relay sent (a close frame
// always brings a reason, '' when it has none), never for the code Dart sets
// after a socket failure or a frame it could not read (no reason at all).
import 'dart:async';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/session_failure.dart';

/// A WebSocket server with a TCP relay in front of it: the relay's own side of
/// each connection can send raw bytes or be reset.
class _Front {
  _Front._(this._listener, this._server);
  final ServerSocket _listener;
  final HttpServer _server;
  final accepted = Completer<Socket>();
  int get port => _listener.port;

  static Future<_Front> start() async {
    final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    server.listen((request) async {
      final peer = await WebSocketTransformer.upgrade(request);
      peer.listen((_) {}, onError: (Object _) {});
    });
    final listener = await ServerSocket.bind(InternetAddress.loopbackIPv4, 0);
    final front = _Front._(listener, server);
    listener.listen((client) async {
      final upstream = await Socket.connect(
        InternetAddress.loopbackIPv4,
        server.port,
      );
      client.listen(
        (data) {
          try {
            upstream.add(data);
          } catch (_) {}
        },
        onDone: upstream.destroy,
        onError: (Object _) => upstream.destroy(),
      );
      upstream.listen(
        (data) {
          try {
            client.add(data);
          } catch (_) {}
        },
        onError: (Object _) {},
      );
      if (!front.accepted.isCompleted) front.accepted.complete(client);
    });
    return front;
  }

  Future<void> close() async {
    await _listener.close();
    await _server.close(force: true);
  }
}

/// SO_LINGER on with a zero time: closing the socket resets the connection.
RawSocketOption _lingerZero() {
  if (Platform.isWindows) {
    // struct linger { u_short l_onoff; u_short l_linger; }
    return RawSocketOption(
      RawSocketOption.levelSocket,
      0x0080,
      Uint8List.fromList([1, 0, 0, 0]),
    );
  }
  // struct linger { int l_onoff; int l_linger; }
  return RawSocketOption(
    RawSocketOption.levelSocket,
    Platform.isMacOS || Platform.isIOS ? 0x0080 : 13,
    Uint8List.fromList([1, 0, 0, 0, 0, 0, 0, 0]),
  );
}

Future<void> _ended(WebSocket socket) {
  final done = Completer<void>();
  socket.listen(
    (_) {},
    onDone: done.complete,
    onError: (Object _) {},
    cancelOnError: false,
  );
  return done.future.timeout(const Duration(seconds: 10));
}

void main() {
  // A widget test earlier in the same run may leave its fake HTTP in place.
  setUpAll(() => HttpOverrides.global = null);

  for (final reason in [null, 'policy']) {
    test(
      'A close frame the relay sent brings its reason, an empty one when it gave none ($reason)',
      () async {
        final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
        server.listen((request) async {
          final peer = await WebSocketTransformer.upgrade(request);
          peer.listen((_) {}, onError: (Object _) {});
          await peer.close(1002, reason);
        });
        addTearDown(() => server.close(force: true));
        final socket = await WebSocket.connect('ws://127.0.0.1:${server.port}/');
        await _ended(socket);
        expect(socket.closeCode, 1002);
        expect(socket.closeReason, reason ?? '');
        expect(SessionFailure.transientCloseCode(socket.closeCode), isFalse);
      },
    );
  }

  test('A frame Dart cannot read ends the socket with its own 1002 and no reason', () async {
    final front = await _Front.start();
    addTearDown(front.close);
    final socket = await WebSocket.connect('ws://127.0.0.1:${front.port}/');
    final ended = _ended(socket);
    // RSV2 set without an extension that defines it: a protocol error.
    (await front.accepted.future).add([0xA1, 0x00]);
    await ended;
    expect(socket.closeCode, 1002);
    expect(socket.closeReason, isNull);
  });

  test('A reset connection ends the socket without a reason, or with a code that is no refusal', () async {
    final front = await _Front.start();
    addTearDown(front.close);
    final socket = await WebSocket.connect('ws://127.0.0.1:${front.port}/');
    final ended = _ended(socket);
    final relaySide = await front.accepted.future;
    relaySide.setRawOption(_lingerZero());
    relaySide.destroy();
    await ended;
    // Which of the two the platform reports depends on where the reset
    // meets the socket; neither may look like the relay's refusal.
    expect(
      socket.closeReason == null ||
          SessionFailure.transientCloseCode(socket.closeCode),
      isTrue,
      reason: 'closeCode ${socket.closeCode}, closeReason ${socket.closeReason}',
    );
    // What this platform reported, for the record.
    // ignore: avoid_print
    print(
      'reset on ${Platform.operatingSystem}: closeCode ${socket.closeCode}, '
      'closeReason ${socket.closeReason}',
    );
  });
}
