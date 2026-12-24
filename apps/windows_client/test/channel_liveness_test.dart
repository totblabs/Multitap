// channel_liveness.dart: the shared-folder and USB sockets notice a line that
// died without a word, and do not end a line that is only busy.
//
// The line here is a real loopback socket. Its far end completes the
// WebSocket handshake by hand and then answers nothing by itself, so a test
// decides whether a ping gets its pong: a WebSocket of dart:io answers every
// ping and could not play a dead line.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/channel_liveness.dart';
import 'package:multitap_client/data/drive_session.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/data/usb_redirection.dart';

import 'drive_session_test.dart' as drive_fixture;
import 'usb_redirection_test.dart' as usb_fixture;

const silence = Duration(milliseconds: 200);

/// The far end of a line that never answers a ping.
class QuietPeer {
  QuietPeer._(this._server);
  final ServerSocket _server;
  Socket? _line;
  final _accepted = Completer<void>();
  int received = 0;

  static Future<QuietPeer> start() async {
    final peer = QuietPeer._(
      await ServerSocket.bind(InternetAddress.loopbackIPv4, 0),
    );
    peer._server.listen(peer._accept);
    return peer;
  }

  Uri get url => Uri.parse('ws://127.0.0.1:${_server.port}/');
  Future<void> get accepted => _accepted.future;

  void _accept(Socket socket) {
    final head = <int>[];
    var upgraded = false;
    socket.listen(
      (bytes) {
        if (upgraded) {
          // Pings, closes and messages of the session: read and never answered.
          received += bytes.length;
          return;
        }
        head.addAll(bytes);
        final text = latin1.decode(head);
        if (!text.contains('\r\n\r\n')) return;
        final key = RegExp(
          r'^sec-websocket-key:\s*(\S+)\s*$',
          multiLine: true,
          caseSensitive: false,
        ).firstMatch(text)!.group(1)!;
        final accept = base64.encode(
          sha1
              .convert(
                latin1.encode('${key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11'),
              )
              .bytes,
        );
        socket.add(
          latin1.encode(
            'HTTP/1.1 101 Switching Protocols\r\n'
            'Upgrade: websocket\r\n'
            'Connection: Upgrade\r\n'
            'Sec-WebSocket-Accept: $accept\r\n\r\n',
          ),
        );
        upgraded = true;
        _line = socket;
        if (!_accepted.isCompleted) _accepted.complete();
      },
      onError: (Object _) {},
      cancelOnError: true,
    );
  }

  /// One unmasked text frame, as a server sends it.
  void send(Object message) {
    final payload = utf8.encode(jsonEncode(message));
    expect(payload.length, lessThan(65536));
    _line!.add([
      0x81,
      if (payload.length < 126) payload.length else ...[
        126,
        payload.length >> 8,
        payload.length & 0xff,
      ],
      ...payload,
    ]);
  }

  /// The pong a working line gives back (an empty one answers an empty ping).
  void pong() => _line!.add(const [0x8a, 0x00]);

  Future<void> close() async {
    _line?.destroy();
    await _server.close();
  }
}

class _RecordingSocket extends Fake implements WebSocket {
  final set = <Duration?>[];
  @override
  set pingInterval(Duration? value) => set.add(value);
}

Future<bool> _until(bool Function() done, Duration limit) async {
  final clock = Stopwatch()..start();
  while (!done()) {
    if (clock.elapsed > limit) return false;
    await Future<void>.delayed(const Duration(milliseconds: 5));
  }
  return true;
}

void main() {
  late QuietPeer peer;
  setUp(() async => peer = await QuietPeer.start());
  tearDown(() => peer.close());

  DriveSession folders() => DriveSession(
    url: drive_fixture.driveUrl,
    token: 'not-persisted',
    sessionId: drive_fixture.sessionId,
    files: drive_fixture.FakeFiles(),
    dialer: (_, _) => WebSocket.connect(peer.url.toString()),
    silence: silence,
    log: ProductLog(),
  );

  UsbSession devices() => UsbSession(
    url: Uri.parse('wss://vdi.example/api/v1/sessions/usb-test/usb'),
    token: 'token',
    sessionId: 'usb-test',
    backend: usb_fixture.FakeBackend(),
    dialer: (_, _) => WebSocket.connect(peer.url.toString()),
    silence: silence,
  );

  test('the wait starts over when something arrives, a few times per silence', () async {
    final socket = _RecordingSocket();
    final liveness = ChannelLiveness(socket, silence: silence);
    expect(socket.set, [silence]);
    // At once: not worth another timer.
    liveness.heard();
    liveness.heard();
    expect(socket.set, [silence]);
    await Future<void>.delayed(silence ~/ 4 + const Duration(milliseconds: 20));
    liveness.heard();
    expect(socket.set, [silence, silence]);
    liveness.heard();
    expect(socket.set, [silence, silence]);
  });

  test('shared folders: a line that died without a word ends the channel', () async {
    final session = folders();
    final clock = Stopwatch()..start();
    await session.start();
    await peer.accepted;
    peer.send(drive_fixture.ready);
    // From here the far end says nothing and answers nothing. The clock starts with the last word sent, not
    // once this test has seen the session ready: on a busy machine that came 90 ms later, and the time left
    // until the end then read as shorter than the rule allows (GitHub, 2026-12-25: 308 ms).
    final sinceQuiet = Stopwatch()..start();
    expect(await _until(() => session.ready, const Duration(seconds: 5)), isTrue);
    expect(
      await _until(() => session.closed, const Duration(seconds: 10)),
      isTrue,
      reason: 'the socket stayed open on a dead line',
    );
    // Asked after one silence, given up after another: never sooner. (A word heard within a quarter of the
    // silence does not start the wait over, so the least is one and three quarters: 350 ms here.)
    expect(sinceQuiet.elapsed, greaterThan(silence * 2 - const Duration(milliseconds: 60)));
    expect(session.error, 'drive_transport_closed');
    // The end is one a session dials again after (channel_redial.dart).
    expect(session.endedUnexpectedly, isTrue);
    expect(clock.elapsed, lessThan(const Duration(seconds: 10)));
  });

  test('shared folders: a busy line whose answers wait is not ended', () async {
    final session = folders();
    await session.start();
    await peer.accepted;
    peer.send(drive_fixture.ready);
    expect(await _until(() => session.ready, const Duration(seconds: 5)), isTrue);
    // Data keeps arriving and no ping is ever answered: the answer is somewhere behind the data.
    final feed = Timer.periodic(
      const Duration(milliseconds: 40),
      (_) => peer.send({'type': 'drive.notice', 'code': 'not_a_known_notice'}),
    );
    addTearDown(feed.cancel);
    await Future<void>.delayed(silence * 8);
    expect(session.closed, isFalse, reason: 'ended a line that was carrying data');
    // Once the data stops too, the line is as dead as any.
    feed.cancel();
    expect(await _until(() => session.closed, const Duration(seconds: 10)), isTrue);
    expect(session.error, 'drive_transport_closed');
  });

  test('shared folders: a silent line that answers stays', () async {
    final session = folders();
    await session.start();
    await peer.accepted;
    peer.send(drive_fixture.ready);
    expect(await _until(() => session.ready, const Duration(seconds: 5)), isTrue);
    // Nothing but the answers to the pings, as on a channel nobody copies over.
    var seen = peer.received;
    final answer = Timer.periodic(const Duration(milliseconds: 20), (_) {
      if (peer.received != seen) {
        seen = peer.received;
        peer.pong();
      }
    });
    addTearDown(answer.cancel);
    await Future<void>.delayed(silence * 8);
    expect(session.closed, isFalse);
    await session.close();
  });

  test('USB devices: a line that died without a word ends the channel', () async {
    final session = devices();
    await session.start();
    await peer.accepted;
    peer.send(usb_fixture.ready);
    final sinceQuiet = Stopwatch()..start();
    expect(
      await _until(() => session.closed, const Duration(seconds: 10)),
      isTrue,
      reason: 'the socket stayed open on a dead line',
    );
    expect(sinceQuiet.elapsed, greaterThan(silence * 2 - const Duration(milliseconds: 60)));
    expect(session.error, 'usb_transport_closed');
  });

  test('USB devices: what arrives starts the wait over', () async {
    final socket = usb_fixture.FakeSocket();
    final session = UsbSession(
      url: Uri.parse('wss://vdi.example/api/v1/sessions/usb-test/usb'),
      token: 'token',
      sessionId: 'usb-test',
      backend: usb_fixture.FakeBackend(),
      dialer: (_, _) async => socket,
      silence: silence,
    );
    await session.start();
    expect(socket.pingInterval, silence);
    socket.pingInterval = null;
    await Future<void>.delayed(silence ~/ 4 + const Duration(milliseconds: 20));
    socket.emit(usb_fixture.ready);
    await Future<void>.delayed(const Duration(milliseconds: 20));
    expect(socket.pingInterval, silence);
    await session.close();
  });

  test('shared folders: what arrives starts the wait over', () async {
    final socket = drive_fixture.DriveSocket();
    final session = DriveSession(
      url: drive_fixture.driveUrl,
      token: 'not-persisted',
      sessionId: drive_fixture.sessionId,
      files: drive_fixture.FakeFiles(),
      dialer: (_, _) async => socket,
      silence: silence,
      log: ProductLog(),
    );
    await session.start();
    expect(socket.pingIntervals, [silence]);
    await Future<void>.delayed(silence ~/ 4 + const Duration(milliseconds: 20));
    socket.emit(drive_fixture.ready);
    await Future<void>.delayed(const Duration(milliseconds: 20));
    expect(socket.pingIntervals, [silence, silence]);
    await session.close();
  });
}
