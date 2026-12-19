import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/connect_race.dart';
import 'package:multitap_client/data/windows_roots.dart';

/// An attempt whose answer the test gives.
class _Attempt {
  final answer = Completer<Socket>();
  bool cancelled = false;
  Future<ConnectionTask<Socket>> open() async =>
      ConnectionTask.fromSocket(answer.future, () {
        cancelled = true;
        // As dart:io does: a cancelled attempt that had no answer ends with an error.
        if (!answer.isCompleted && endsOnCancel) {
          answer.completeError(const SocketException('cancelled'));
        }
      });
  _Attempt({this.endsOnCancel = true});
  final bool endsOnCancel;
}

const _step = Duration(milliseconds: 60);

void main() {
  late ServerSocket server;
  final accepted = <Socket>[];
  final closed = <Socket>{};

  setUp(() async {
    accepted.clear();
    closed.clear();
    server = await ServerSocket.bind(InternetAddress.loopbackIPv4, 0);
    server.listen((socket) {
      accepted.add(socket);
      socket.listen(
        (_) {},
        onDone: () => closed.add(socket),
        onError: (Object _) => closed.add(socket),
        cancelOnError: true,
      );
    });
  });
  tearDown(() => server.close());

  Future<Socket> real() => Socket.connect(server.address, server.port);

  /// Runs the race over [attempts], one for each opening.
  ({
    ConnectionTask<Socket> task,
    List<ConnectRaceResult> connected,
    int Function() opened,
  })
  race(List<_Attempt> attempts, {int waits = 5}) {
    var opened = 0;
    final connected = <ConnectRaceResult>[];
    final task = raceConnect(
      () => attempts[opened++].open(),
      waits: List.filled(waits, _step),
      onConnected: connected.add,
    );
    return (task: task, connected: connected, opened: () => opened);
  }

  test('an answered attempt is used and no other is made', () async {
    final attempts = [_Attempt(), _Attempt()];
    final run = race(attempts);
    attempts[0].answer.complete(real());
    final socket = await run.task.socket;
    await Future<void>.delayed(_step * 3);
    expect(run.opened(), 1);
    expect(run.connected.single.attempts, 1);
    socket.destroy();
  });

  test('a lost request: a fresh attempt beside it gets through', () async {
    final attempts = [_Attempt(), _Attempt(), _Attempt()];
    final run = race(attempts);
    attempts[1].answer.complete(real());
    final clock = Stopwatch()..start();
    final socket = await run.task.socket;
    expect(clock.elapsed, lessThan(_step * 5));
    expect(attempts[0].cancelled, isTrue);
    expect(run.connected.single.attempts, 2);
    await Future<void>.delayed(_step * 3);
    expect(run.opened(), 2, reason: 'no attempt after the connection stands');
    socket.destroy();
  });

  test('a first attempt that answers late after all is closed', () async {
    final attempts = [_Attempt(endsOnCancel: false), _Attempt()];
    final run = race(attempts);
    attempts[1].answer.complete(real());
    final socket = await run.task.socket;
    await Future<void>.delayed(_step);
    final late = await real();
    attempts[0].answer.complete(late);
    await Future<void>.delayed(_step * 3);
    expect(accepted, hasLength(2));
    expect(
      closed,
      hasLength(1),
      reason: 'the late one is closed, the used one is not',
    );
    socket.destroy();
  });

  test('a refusal is the answer when no attempt is open', () async {
    final attempts = [_Attempt(), _Attempt()];
    final run = race(attempts);
    attempts[0].answer.completeError(const SocketException('refused'));
    await expectLater(
      run.task.socket,
      throwsA(
        isA<SocketException>().having((e) => e.message, 'message', 'refused'),
      ),
    );
    await Future<void>.delayed(_step * 3);
    expect(run.opened(), 1, reason: 'the caller decides when to try again');
    expect(run.connected, isEmpty);
  });

  test('a refusal does not end an attempt that is still open', () async {
    final attempts = [_Attempt(), _Attempt(), _Attempt(), _Attempt()];
    final run = race(attempts, waits: 1);
    await Future<void>.delayed(_step * 2);
    expect(run.opened(), 2);
    attempts[0].answer.completeError(const SocketException('refused'));
    await Future<void>.delayed(_step);
    attempts[1].answer.complete(real());
    (await run.task.socket).destroy();
    expect(run.connected.single.attempts, 2);
  });

  // Windows tells a refusal only after 2 s. Attempts that kept starting
  // meanwhile each hid the last one's refusal, and a server that was off was
  // told after 7.5 s instead of 2.
  test('after a refusal no further attempt starts', () async {
    final attempts = [for (var i = 0; i < 6; i++) _Attempt()];
    final run = race(attempts);
    while (run.opened() < 2) {
      await Future<void>.delayed(const Duration(milliseconds: 1));
    }
    attempts[0].answer.completeError(const SocketException('refused'));
    await Future<void>.delayed(_step * 4);
    expect(run.opened(), 2);
    final failed = expectLater(
      run.task.socket,
      throwsA(
        isA<SocketException>().having((e) => e.message, 'message', 'second'),
      ),
    );
    attempts[1].answer.completeError(const SocketException('second'));
    await failed;
    expect(run.opened(), 2);
  });

  test('the last error is told when every attempt failed', () async {
    final attempts = [_Attempt(), _Attempt()];
    final run = race(attempts, waits: 1);
    final failed = expectLater(
      run.task.socket,
      throwsA(
        isA<SocketException>().having((e) => e.message, 'message', 'second'),
      ),
    );
    await Future<void>.delayed(_step * 2);
    attempts[0].answer.completeError(const SocketException('first'));
    attempts[1].answer.completeError(const SocketException('second'));
    await failed;
  });

  test('an opening that fails itself counts as an answer', () async {
    final task = raceConnect(() async => throw const SocketException('lookup'));
    await expectLater(task.socket, throwsA(isA<SocketException>()));
  });

  test('cancelling ends every attempt and starts none', () async {
    final attempts = [_Attempt(), _Attempt(endsOnCancel: false), _Attempt()];
    final run = race(attempts);
    final failed = expectLater(
      run.task.socket,
      throwsA(isA<SocketException>()),
    );
    await Future<void>.delayed(_step * 3 ~/ 2);
    expect(run.opened(), 2);
    run.task.cancel();
    await failed;
    expect(attempts[0].cancelled && attempts[1].cancelled, isTrue);
    attempts[1].answer.complete(real());
    await Future<void>.delayed(_step * 3);
    expect(run.opened(), 2);
    expect(closed, hasLength(1), reason: 'what still came is closed');
  });

  test(
    'over a server: one request, though the first connection never stood',
    () async {
      final web = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      addTearDown(() => web.close(force: true));
      var requests = 0;
      web.listen((request) async {
        requests++;
        final socket = await WebSocketTransformer.upgrade(request);
        socket.listen(socket.add, onDone: socket.close);
      });
      var opened = 0;
      final connected = <ConnectRaceResult>[];
      final client = brokerHttpClient(
        roots: WindowsRoots(
          ask: (_, _) => fail('Windows was asked'),
          connect: (_, _) async => opened++ == 0
              ? ConnectionTask.fromSocket(Completer<Socket>().future, () {})
              : await Socket.startConnect(web.address, web.port),
        ),
        onConnected: connected.add,
      );
      addTearDown(() => client.close(force: true));
      final clock = Stopwatch()..start();
      final socket = await WebSocket.connect(
        'wss://server.example/relay',
        customClient: client,
      );
      expect(clock.elapsedMilliseconds, inInclusiveRange(900, 2500));
      socket.add('picture');
      expect(await socket.first, 'picture');
      await socket.close();
      expect(requests, 1);
      expect(opened, 2);
      expect(connected.single.attempts, 2);
    },
    skip: Platform.isWindows ? false : 'The roots are Windows only',
  );
}
