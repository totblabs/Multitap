import 'dart:async';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/network_return.dart';

const _away = BrokerException('network_error', 0, 'dns');

/// What the window gives the wait, and what came of it.
class _Window {
  final wait = NetworkReturn();
  Future<void> Function() server = () async => throw _away;
  int asked = 0, back = 0, over = 0;

  void lose({bool itsServer = false}) => wait.start(
    ask: () {
      asked++;
      return server();
    },
    back: () => back++,
    over: () => over++,
    server: itsServer,
  );
}

void main() {
  for (final (what, answer) in <(String, Future<void> Function())>[
    ('an answer', () async {}),
    // The desktop is in use by now: the window says so when it connects.
    (
      'a refusal',
      () async => throw const BrokerException('desktop_busy', 409),
    ),
    (
      'an ended sign-in',
      () async => throw const BrokerException('session_expired', 401),
    ),
    // Its proxy, or its closed port: the connection has a wait for that.
    (
      'a restarting server',
      () async =>
          throw const BrokerException('network_error', 0, 'connection_refused'),
    ),
  ]) {
    testWidgets('the window connects again once at $what, 5 s after the '
        'network is back at the latest', (t) async {
      final w = _Window()..lose();
      expect(w.wait.waiting, isTrue);
      await t.pump(const Duration(minutes: 3));
      expect(w.asked, 36, reason: 'every 5 s');
      expect(w.back, 0);
      w.server = answer;
      await t.pump(const Duration(seconds: 5));
      expect((w.back, w.over), (1, 0));
      expect(w.wait.waiting, isFalse);
      await t.pump(const Duration(minutes: 5));
      expect((w.asked, w.back), (37, 1), reason: 'and asks no more');
      w.wait.renew();
    });
  }

  testWidgets('a server that stays away is waited for until it answers for '
      'itself', (t) async {
    final w = _Window();
    w.server = () async =>
        throw const BrokerException('network_error', 0, 'connection_refused');
    w.lose(itsServer: true);
    expect(w.wait.waitingForServer, isTrue);
    await t.pump(const Duration(minutes: 3));
    expect((w.asked, w.back), (36, 0), reason: 'every 5 s');
    // Its proxy is up first, and the network is gone for a moment.
    for (final other in const [
      BrokerException('server_restarting', 502),
      _away,
    ]) {
      w.server = () async => throw other;
      await t.pump(const Duration(minutes: 1));
      expect(w.back, 0);
    }
    w.server = () async => throw const BrokerException('desktop_busy', 409);
    await t.pump(const Duration(seconds: 5));
    expect((w.asked, w.back, w.over), (61, 1, 0));
    expect(w.wait.waitingForServer, isFalse);
    w.wait.renew();
  });

  testWidgets('a server that says nothing at all is away', (t) async {
    final w = _Window()..server = () => Completer<void>().future;
    w.lose();
    await t.pump(const Duration(seconds: 5));
    expect(w.asked, 1);
    await t.pump(const Duration(seconds: 12));
    expect(w.asked, 1, reason: '8 s for the answer, then 5 s');
    await t.pump(const Duration(seconds: 1));
    expect((w.asked, w.back), (2, 0));
    w.wait.renew();
    // The question that was still open ends by itself.
    await t.pump(NetworkReturn.answer);
    expect((w.asked, w.back), (2, 0));
  });

  testWidgets('it ends after half an hour, also across connections that fail '
      'again', (t) async {
    final w = _Window()..lose();
    for (var tries = 1; tries <= 2; tries++) {
      await t.pump(const Duration(minutes: 10));
      // The question is answered, the connection after it is not.
      w.server = () async {};
      await t.pump(const Duration(seconds: 5));
      expect(w.back, tries);
      w.server = () async => throw _away;
      w.lose();
      expect(w.wait.waiting, isTrue);
    }
    await t.pump(const Duration(minutes: 10));
    expect((w.wait.waiting, w.over), (false, 1));
    final asked = w.asked;
    w.lose();
    expect(w.wait.waiting, isFalse, reason: 'its time is over');
    await t.pump(const Duration(minutes: 5));
    expect(w.asked, asked);
    // A picture, or the person's own press: the next loss has it all again.
    w.wait.renew();
    w.lose();
    await t.pump(const Duration(minutes: 29));
    expect((w.wait.waiting, w.over), (true, 1));
    await t.pump(const Duration(minutes: 1));
    expect((w.wait.waiting, w.over), (false, 2));
  });

  testWidgets('a question still open when the window did something else says '
      'nothing any more', (t) async {
    final answer = Completer<void>();
    final w = _Window()..server = () => answer.future;
    w.lose();
    await t.pump(const Duration(seconds: 5));
    w.wait.stop();
    answer.complete();
    await t.pump(const Duration(seconds: 10));
    expect((w.asked, w.back, w.over), (1, 0, 0));
    w.wait.renew();
  });

  testWidgets('away from the app nothing is asked, back in it at once', (
    t,
  ) async {
    final w = _Window()..lose();
    await t.pump(const Duration(seconds: 5));
    w.wait.pause();
    await t.pump(const Duration(minutes: 4));
    expect(w.asked, 1);
    w.wait.now();
    await t.pump();
    expect(w.asked, 2);
    // And at its usual pace from there.
    await t.pump(const Duration(seconds: 5));
    expect(w.asked, 3);
    // A question on its way is not asked twice.
    final answer = Completer<void>();
    w.server = () => answer.future;
    w.wait.now();
    w.wait.now();
    expect(w.asked, 4);
    // Away while it is open, and still no network: nothing until the return.
    w.wait.pause();
    answer.completeError(_away);
    await t.pump(const Duration(minutes: 1));
    expect(w.asked, 4);
    w.server = () async {};
    w.wait.now();
    await t.pump();
    expect((w.asked, w.back), (5, 1));
    w.wait.renew();
  });
}
