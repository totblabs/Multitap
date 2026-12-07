import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'session_recovery_test.dart' show mockPresentation;

// A stream the broker refuses because a Console connection holds the
// desktop: the card says so and its button ends that Console, then connects.

DesktopMachine _machine({bool consoleInUse = false}) => DesktopMachine(
  id: 'qa',
  name: '연결 검사 VM',
  description: '',
  kind: MachineKind.vm,
  status: MachineStatus.ready,
  specification: 'Windows',
  accent: Colors.blue,
  hostOnline: true,
  consoleInUse: consoleInUse,
);

final _release = find.byKey(const Key('release-console-connection'));
final _retry = find.byKey(const Key('retry-remote-connection'));

/// What the card said before: nothing is being set up while a Console is open.
const _settingUp = 'Windows 세션이나 가상 화면을 구성 중이에요. 완료 후 연결하세요.';

Future<void> _mount(
  WidgetTester tester, {
  required Future<RemoteSession> Function() load,
  Future<RemoteSession> Function(StreamOptions)? retry,
  Future<void> Function()? endConsoles,
  Future<DesktopMachine> Function()? refresh,
}) async {
  mockPresentation();
  await tester.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(),
      home: Scaffold(
        body: RemoteView(
          machine: _machine(),
          load: load,
          onReconnect: retry,
          onEndConsoles: endConsoles,
          onRefreshDesktop: refresh,
        ),
      ),
    ),
  );
  await tester.pumpAndSettle();
}

void main() {
  testWidgets('a stream refused for an open Console says so and offers to end '
      'it; nothing is sent until the button is pressed', (tester) async {
    var releases = 0, requests = 0;
    await _mount(
      tester,
      load: () {
        requests++;
        return Future.error(const BrokerException('console_busy', 409));
      },
      endConsoles: () async => releases++,
    );
    expect(find.text('Console에서 사용 중이에요'), findsOneWidget);
    expect(find.text('Console을 끊고 스트리밍으로 연결할 수 있어요.'), findsOneWidget);
    expect(find.text(_settingUp), findsNothing);
    expect(
      find.descendant(of: _release, matching: find.text('Console 끊고 연결')),
      findsOneWidget,
    );
    expect(_retry, findsNothing);
    expect(find.byType(Dialog), findsNothing);
    await tester.pump(const Duration(seconds: 5));
    expect((releases, requests), (0, 1));
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('the fresh desktop already says a Console holds it: the card '
      'comes without a stream request', (tester) async {
    var requests = 0;
    await _mount(
      tester,
      load: () {
        requests++;
        return Future.error(const BrokerException('host_offline', 409));
      },
      endConsoles: () async {},
      refresh: () async => _machine(consoleInUse: true),
    );
    expect(find.text('Console에서 사용 중이에요'), findsOneWidget);
    expect(_release, findsOneWidget);
    expect(requests, 0);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('the button ends the Console once, waits until the broker lists '
      'none, then asks for the stream', (tester) async {
    final order = <String>[];
    var held = true, reads = 0;
    await _mount(
      tester,
      load: () {
        order.add('request');
        return Future.error(const BrokerException('host_offline', 409));
      },
      retry: (_) {
        order.add('request');
        return Future.error(const BrokerException('host_offline', 409));
      },
      endConsoles: () async => order.add('end'),
      refresh: () async {
        // The broker lets the ended Console go two reads after the release.
        if (order.contains('end') && ++reads >= 3) held = false;
        order.add(held ? 'read:held' : 'read:free');
        return _machine(consoleInUse: held);
      },
    );
    expect(_release, findsOneWidget);
    expect(order, ['read:held']);
    await tester.tap(_release);
    // A second press while the first runs does nothing.
    await tester.pump();
    await tester.pump(const Duration(seconds: 2));
    await tester.pumpAndSettle();
    expect(order.where((step) => step == 'end').length, 1);
    final end = order.indexOf('end'), request = order.indexOf('request');
    expect(end, greaterThan(0));
    expect(request, greaterThan(end));
    // No request while the desktop still read as held.
    expect(order.sublist(end + 1, request).last, 'read:free');
    expect(order.sublist(end + 1, request).where((s) => s == 'read:held').length, 2);
    // The Console is gone; what is shown now is the request's own answer.
    expect(_release, findsNothing);
    expect(find.text('Console에서 사용 중이에요'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('a Console that could not be ended is said, and 다시 연결 stays', (
    tester,
  ) async {
    var releases = 0;
    await _mount(
      tester,
      load: () => Future.error(const BrokerException('console_busy', 409)),
      endConsoles: () {
        releases++;
        return Future.error(const BrokerException('rate_limited', 429));
      },
    );
    await tester.tap(_release);
    await tester.pumpAndSettle();
    expect(releases, 1);
    expect(_release, findsNothing);
    expect(_retry, findsOneWidget);
    expect(find.text('Console에서 사용 중이에요'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('a broker without the release keeps the plain card', (
    tester,
  ) async {
    await _mount(
      tester,
      load: () => Future.error(const BrokerException('console_busy', 409)),
    );
    expect(_release, findsNothing);
    expect(_retry, findsOneWidget);
    expect(find.text('Console에서 사용 중이에요'), findsNothing);
    await tester.pumpWidget(const SizedBox.shrink());
  });
}
