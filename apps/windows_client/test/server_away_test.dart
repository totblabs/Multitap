// A server that stays away for longer than a lost stream is recovered for:
// its port is closed, or only its proxy answers. An open desktop goes on
// waiting for it and connects again by itself. Fake time, sockets, media and
// server answers.
import 'dart:async';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/network_return.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_change_robustness_test.dart' show ViewFixture, mockWindow;
import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket;
import 'restart_recovery_test.dart' show hostAway, refused;
import 'viewport_session_test.dart' show ResizeMedia;

const _proxy = BrokerException('server_restarting', 502);

/// The window of one desktop, the server it asks and that desktop's Host.
class _Desktop {
  _Desktop(this.t);
  final WidgetTester t;
  final fixtures = <ViewFixture>[];

  /// What every request meets while the server is away.
  Object? gone;

  /// What only a request for a connection meets.
  Object? fails;
  bool host = true;
  int questions = 0, connects = 0, tries = 0;

  Finder get card => find.byKey(const Key('retry-remote-connection'));
  Finder get line => find.text(serverRestartingMessage);

  void _answer() {
    final error = gone;
    if (error != null) throw error;
  }

  RemoteSession _connect() {
    connects++;
    final socket = SessionSocket(), media = ResizeMedia();
    final id = 'server-away-${fixtures.length}';
    final session = RemoteSession(
      connection: BrokerConnection(
        sessionId: id,
        webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/$id'),
        reservation: BrokerSessionReservation(() async => _answer()),
        epochMedia: true,
        viewportProvisioning: true,
        options: const StreamOptions(),
      ),
      token: 'fixture-only',
      media: media,
      dialer: (_, _) async => socket,
    );
    fixtures.add(ViewFixture(socket, media, session));
    return session;
  }

  Future<void> open() async {
    t.view.physicalSize = const Size(800, 600);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    await mockWindow(t);
    Future<RemoteSession> connect() async {
      tries++;
      _answer();
      final error = fails;
      if (error != null) throw error;
      if (!host) throw const BrokerException('host_offline', 409);
      return _connect();
    }

    await t.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: machine(1),
          clock: t.binding.clock.now,
          load: connect,
          onRefreshDesktop: () async {
            _answer();
            return host ? machine(1) : hostAway(id: 'qa-vm');
          },
          onCheckTakeover: () async {
            questions++;
            _answer();
          },
          onReconnect: (_) => connect(),
        ),
      ),
    );
    await t.pump();
    await t.pump();
  }

  Future<void> picture() => fixtures.last.initialFrame(t);

  void lose() => fixtures.last.socket.incoming.addError(
    const SocketException('PRIVATE_TEXT'),
  );

  Future<void> seconds(int count) async {
    for (var second = 0; second < count; second++) {
      await t.pump(const Duration(seconds: 1));
    }
  }

  Future<void> close() async {
    await t.pumpWidget(const SizedBox());
    for (final fixture in fixtures) {
      unawaited(fixture.session.close());
    }
    await t.pump(const Duration(seconds: 3));
    for (final fixture in fixtures) {
      await fixture.media.events.close();
    }
  }
}

void main() {
  for (final (what, gone) in [
    ('whose server refuses for ten minutes', refused),
    ('whose server leaves only its proxy for ten minutes', _proxy),
  ]) {
    testWidgets('An open desktop $what connects again by itself, also when its '
        'Host needs a minute more', (t) async {
      final d = _Desktop(t);
      try {
        await d.open();
        await d.picture();
        d.gone = gone;
        d.lose();
        // Longer than the recovery: a restart, waited for as one.
        await d.seconds(60);
        expect(d.line, findsOneWidget);
        expect(d.card, findsNothing);
        // Longer than a restart: the card says the same, and there is one
        // quiet question every 5 s.
        await d.seconds(120);
        expect(d.card, findsOneWidget);
        expect(d.line, findsOneWidget);
        final asked = d.questions;
        await d.seconds(420);
        expect(d.questions, asked + 84);
        expect(d.card, findsOneWidget);
        d.host = false;
        d.gone = null;
        await d.seconds(60);
        expect(d.card, findsNothing, reason: 'It waits for the Host.');
        expect(d.connects, 1);
        d.host = true;
        await d.seconds(2);
        expect(d.connects, 2);
        await d.picture();
        expect(d.line, findsNothing);
        final over = d.questions;
        await d.seconds(20);
        expect(d.questions, over, reason: 'Connected: no more questions.');
        expect(d.connects, 2);
      } finally {
        await d.close();
      }
    });
  }

  testWidgets('An open desktop whose server is back after a minute and a half '
      'waits for its Host too', (t) async {
    final d = _Desktop(t);
    try {
      await d.open();
      await d.picture();
      d.gone = refused;
      d.lose();
      await d.seconds(90);
      expect(d.line, findsOneWidget);
      d.host = false;
      d.gone = null;
      await d.seconds(60);
      expect(d.card, findsNothing);
      expect(d.connects, 1);
      d.host = true;
      await d.seconds(2);
      expect(d.connects, 2);
      await d.picture();
    } finally {
      await d.close();
    }
  });

  testWidgets('An open desktop waits half an hour for its server, not longer', (
    t,
  ) async {
    final d = _Desktop(t);
    try {
      await d.open();
      await d.picture();
      d.gone = refused;
      d.lose();
      await d.seconds(180);
      expect(d.line, findsOneWidget);
      await t.pump(NetworkReturn.limit);
      expect(d.card, findsOneWidget);
      expect(d.line, findsNothing);
      final asked = d.questions;
      await t.pump(const Duration(minutes: 5));
      expect(d.questions, asked);
      expect(d.connects, 1);
    } finally {
      await d.close();
    }
  });

  testWidgets('A server that answers but gives no connection is not asked for '
      'one without end', (t) async {
    final d = _Desktop(t);
    Future<void> minutes(int count) async {
      for (var turn = 0; turn < count * 12; turn++) {
        await t.pump(const Duration(seconds: 5));
      }
    }

    try {
      await d.open();
      await d.picture();
      d.gone = refused;
      d.lose();
      await d.seconds(60);
      expect(d.line, findsOneWidget);
      d.gone = null;
      d.fails = _proxy;
      final before = d.tries;
      await minutes(5);
      expect(d.tries, greaterThan(before), reason: 'It is waited for.');
      // Half an hour in all, as for a server that is away.
      await minutes(33);
      expect(d.card, findsOneWidget);
      final tried = d.tries;
      await minutes(5);
      expect(d.tries, tried);
      expect(d.connects, 1);
      // The person asks again: the server gives connections by now.
      d.fails = null;
      await t.tap(d.card);
      await d.seconds(2);
      expect(d.connects, 2);
      await d.picture();
    } finally {
      await d.close();
    }
  });

  testWidgets('A window that has shown nothing yet waits as long as a restart '
      'takes, then leaves it to the person', (t) async {
    final d = _Desktop(t)..gone = refused;
    try {
      await d.open();
      await d.seconds(60);
      expect(d.line, findsOneWidget);
      expect(d.card, findsNothing);
      await d.seconds(90);
      expect(d.card, findsOneWidget);
      expect(d.line, findsNothing);
      final asked = d.questions;
      await d.seconds(60);
      expect(d.questions, asked);
    } finally {
      await d.close();
    }
  });
}
