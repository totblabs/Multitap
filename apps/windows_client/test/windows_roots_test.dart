import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/windows_roots.dart';

class FakeSocket extends Fake implements Socket {}

const missingRoot = HandshakeException(
  'Handshake error in client',
  OSError('CERTIFICATE_VERIFY_FAILED: unable to get local issuer certificate'),
);

/// Each attempt: the roots it used, and how it ends.
class Attempts {
  Attempts(this.results);
  final List<Object> results;
  final roots = <SecurityContext?>[];
  var cancelled = 0;

  Future<ConnectionTask<Socket>> call(Uri uri, SecurityContext? context) async {
    final result = results[roots.length];
    roots.add(context);
    final socket = switch (result) {
      Future<Socket> pending => pending,
      Socket socket => Future<Socket>.value(socket),
      // As on a network: the failure comes after the caller is listening.
      _ => Future<Socket>.delayed(Duration.zero, () => throw result),
    };
    return ConnectionTask.fromSocket(socket, () => cancelled++);
  }
}

void main() {
  final uri = Uri.parse('https://server.example/healthz');
  final stored = SecurityContext();

  WindowsRoots roots(
    Attempts attempts,
    Future<bool> Function(String, int) ask, {
    Duration wait = const Duration(seconds: 5),
    Duration quiet = const Duration(seconds: 10),
  }) => WindowsRoots(
    ask: ask,
    load: () => stored,
    connect: attempts.call,
    wait: wait,
    quiet: quiet,
  );

  test('a connection that works never asks Windows', () async {
    final socket = FakeSocket();
    final attempts = Attempts([socket]);
    final task = await roots(
      attempts,
      (_, _) => fail('Windows was asked'),
    ).connect(uri);
    expect(await task.socket, same(socket));
    expect(attempts.roots, [null]);
  });

  test('a root Windows accepts is read and used from then on', () async {
    final socket = FakeSocket();
    final attempts = Attempts([missingRoot, socket, socket]);
    final asked = <String>[];
    final subject = roots(attempts, (host, port) async {
      asked.add('$host:$port');
      return true;
    });
    expect(await (await subject.connect(uri)).socket, same(socket));
    await (await subject.connect(uri)).socket;
    expect(asked, ['server.example:443']);
    expect(attempts.roots, [null, same(stored), same(stored)]);
  });

  test('a server Windows refuses stays refused, without a retry', () async {
    final attempts = Attempts([missingRoot, missingRoot]);
    var asked = 0;
    final subject = roots(attempts, (_, _) async {
      asked++;
      return false;
    });
    for (var i = 0; i < 2; i++) {
      await expectLater(
        (await subject.connect(uri)).socket,
        throwsA(same(missingRoot)),
      );
    }
    expect(asked, 1, reason: 'not again within the quiet time');
    expect(attempts.roots, [null, null]);
  });

  test('a certificate still refused with the new roots fails', () async {
    final attempts = Attempts([missingRoot, missingRoot]);
    final subject = roots(attempts, (_, _) async => true);
    await expectLater(
      (await subject.connect(uri)).socket,
      throwsA(same(missingRoot)),
    );
    expect(attempts.roots, [null, same(stored)]);
  });

  test('a failed question keeps the certificate error', () async {
    final attempts = Attempts([missingRoot]);
    final subject = roots(
      attempts,
      (_, _) async => throw const OSError('winhttp'),
    );
    await expectLater(
      (await subject.connect(uri)).socket,
      throwsA(same(missingRoot)),
    );
  });

  test('other failures are not a question of roots', () async {
    const errors = [
      HandshakeException('Connection terminated during handshake'),
      SocketException('refused'),
    ];
    for (final error in errors) {
      final attempts = Attempts([error]);
      final subject = roots(attempts, (_, _) => fail('Windows was asked'));
      await expectLater(
        (await subject.connect(uri)).socket,
        throwsA(same(error)),
      );
    }
  });

  test('connections that fail together ask once', () async {
    final socket = FakeSocket();
    final attempts = Attempts([missingRoot, missingRoot, socket, socket]);
    final answer = Completer<bool>();
    var asked = 0;
    final subject = roots(attempts, (_, _) {
      asked++;
      return answer.future;
    });
    final first = await subject.connect(uri);
    final second = await subject.connect(uri);
    final both = Future.wait([first.socket, second.socket]);
    await pumpEventQueue();
    answer.complete(true);
    expect(await both, [same(socket), same(socket)]);
    expect(asked, 1);
  });

  test('a late answer serves the next connection', () async {
    final socket = FakeSocket();
    final attempts = Attempts([missingRoot, socket]);
    final answer = Completer<bool>();
    final subject = roots(
      attempts,
      (_, _) => answer.future,
      wait: const Duration(milliseconds: 20),
    );
    await expectLater(
      (await subject.connect(uri)).socket,
      throwsA(same(missingRoot)),
    );
    answer.complete(true);
    await pumpEventQueue();
    expect(await (await subject.connect(uri)).socket, same(socket));
    expect(attempts.roots, [null, same(stored)]);
  });

  test('a cancelled connection is not opened again', () async {
    final attempts = Attempts([missingRoot]);
    final answer = Completer<bool>();
    final subject = roots(attempts, (_, _) => answer.future);
    final task = await subject.connect(uri);
    final ended = expectLater(task.socket, throwsA(same(missingRoot)));
    await pumpEventQueue();
    task.cancel();
    answer.complete(true);
    await ended;
    expect(attempts.roots, [null]);
    expect(attempts.cancelled, 1);
  });
}
