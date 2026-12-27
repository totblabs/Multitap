// display-moment-v1: a Host that looks at its display for a moment changes
// neither the card nor its button, and a press in that time connects once the
// Host has finished. Widget and model checks only: no broker, no Host.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_cleanup.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/models/virtual_display.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/display_moment.dart';
import 'package:multitap_client/ui/workspace_shell.dart';
import 'helpers/stream_connect_consent.dart';

const _id = 'pve-149';

DesktopMachine _vm({
  bool ready = true,
  StreamPreparation? preparation,
  SessionCleanupState cleanup = const SessionCleanupState(),
  VirtualDisplayState display = const VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
  ),
  bool hostOnline = true,
  bool consoleInUse = false,
  String? vmState,
  String? reason,
}) => DesktopMachine(
  id: _id,
  consoleInUse: consoleInUse,
  name: 'TESTER',
  description: '',
  kind: MachineKind.vm,
  status: ready ? MachineStatus.ready : MachineStatus.awaitingHost,
  specification: 'Windows 11',
  accent: Colors.blue,
  hostOnline: hostOnline,
  interactiveSession: true,
  virtualDisplayReady: ready,
  streamPreparation: preparation,
  powerState: 'running',
  powerStale: false,
  virtualMonitorControl: true,
  vmState: vmState,
  vmStateReason: reason,
  display: display,
  monitors: const [
    RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
  ],
  sessionCleanup: cleanup,
);

DesktopMachine _looking([
  StreamPreparation? preparation = StreamPreparation.display,
]) => _vm(ready: false, preparation: preparation);

SessionCleanupState _ended() => SessionCleanupState(
  pending: true,
  phase: 'awaiting_capabilities',
  checkedAt: DateTime.now().toUtc(),
);

class _Calls {
  int opens = 0;
  Future<RemoteSession> connect(
    String id, {
    StreamOptions options = const StreamOptions(),
  }) async => throw StateError('fixture only');
  Future<SessionWindowOpenResult?> open(
    DesktopMachine machine,
    SessionDisplayMode mode,
    StreamOptions options,
  ) async {
    opens++;
    return null;
  }

  void nothing() {}
}

Future<void> _shell(WidgetTester t, DesktopMachine machine, _Calls calls) =>
    t.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: WorkspaceShell(
          onSignOut: calls.nothing,
          onRefresh: calls.nothing,
          onRecheck: calls.nothing,
          machines: [machine],
          displayName: 'tester',
          serverOrigin: 'https://cloud.example.com',
          localMonitors: 1,
          onConnect: calls.connect,
          onOpenWindow: calls.open,
        ),
      ),
    );

Future<_Calls> _card(WidgetTester t, DesktopMachine machine) async {
  final calls = _Calls();
  t.view.devicePixelRatio = 1;
  t.view.physicalSize = const Size(1200, 900);
  addTearDown(t.view.resetPhysicalSize);
  addTearDown(t.view.resetDevicePixelRatio);
  await _shell(t, machine, calls);
  await t.pumpAndSettle();
  return calls;
}

final _connect = find.byKey(const Key('open-$_id'));
final _refresh = find.byKey(const Key('attention-$_id'));
final _question = find.byKey(const Key('connect-confirm-dialog'));

void main() {
  for (final (name, state) in [
    ('not ready', StreamPreparation.display),
    ('checking', StreamPreparation.checking),
    ('no reason given', null),
  ]) {
    testWidgets('a press during which the card changes and changes back asks '
        '($name)', (t) async {
      final calls = await _card(t, _vm());
      final press = await t.startGesture(t.getCenter(_connect));
      await t.pump(const Duration(milliseconds: 30));
      await _shell(t, _looking(state), calls);
      await t.pump(const Duration(milliseconds: 30));
      expect(_connect, findsOneWidget);
      expect(_refresh, findsNothing);
      await press.up();
      await t.pump();
      expect(_question, findsOneWidget);
      await _shell(t, _vm(), calls);
      await acceptStreamConnect(t, _id);
      await t.pump();
      await t.pump();
      expect(calls.opens, 1);
      await t.pumpWidget(const SizedBox());
    });
  }

  testWidgets('a yes given during the moment connects once, when it is over', (
    t,
  ) async {
    final calls = await _card(t, _vm());
    await t.tap(_connect);
    await t.pump();
    await _shell(t, _looking(), calls);
    await acceptStreamConnect(t, _id);
    await t.pump(const Duration(seconds: 1));
    expect(calls.opens, 0);
    expect(find.textContaining('연결하는 중'), findsWidgets);
    await _shell(t, _vm(), calls);
    await t.pump();
    await t.pump();
    expect(calls.opens, 1);
    expect(find.textContaining('연결 상태가 바뀌었어요'), findsNothing);
    await t.pumpWidget(const SizedBox());
  });

  testWidgets('the moment after a connection ended keeps the button too', (
    t,
  ) async {
    final calls = await _card(t, _vm(cleanup: _ended()));
    final press = await t.startGesture(t.getCenter(_connect));
    await _shell(t, _looking(StreamPreparation.checking), calls);
    await t.pump(const Duration(milliseconds: 50));
    await _shell(t, _vm(), calls);
    await t.pump(const Duration(milliseconds: 50));
    await press.up();
    await t.pump();
    expect(_question, findsOneWidget);
    await t.pumpWidget(const SizedBox());
  });

  testWidgets('a display that stays away is said after five seconds', (
    t,
  ) async {
    final calls = await _card(t, _vm());
    await _shell(t, _looking(), calls);
    await t.pump(const Duration(milliseconds: 4900));
    expect(_connect, findsOneWidget);
    // Lists that go on saying the same do not make the moment longer.
    await _shell(t, _looking(StreamPreparation.checking), calls);
    await t.pump(const Duration(milliseconds: 200));
    expect(_connect, findsNothing);
    expect(_refresh, findsOneWidget);
    await _shell(t, _looking(), calls);
    await t.pump(const Duration(seconds: 1));
    expect(_refresh, findsOneWidget);
    // Ready again: the next moment counts from its own beginning.
    await _shell(t, _vm(), calls);
    await t.pump();
    await _shell(t, _looking(), calls);
    await t.pump(const Duration(seconds: 1));
    expect(_connect, findsOneWidget);
    await t.pumpWidget(const SizedBox());
  });

  testWidgets('a yes does not wait for a display that stays away', (t) async {
    final calls = await _card(t, _vm());
    await _shell(t, _looking(), calls);
    await t.tap(_connect);
    await acceptStreamConnect(t, _id);
    expect(find.textContaining('연결하는 중'), findsWidgets);
    await t.pump(const Duration(seconds: 5));
    await t.pump();
    expect(calls.opens, 0);
    expect(find.textContaining('연결하는 중'), findsNothing);
    expect(_refresh, findsOneWidget);
    // Nothing opens by itself later.
    await _shell(t, _vm(), calls);
    await t.pump();
    await t.pump();
    expect(calls.opens, 0);
    await t.pumpWidget(const SizedBox());
  });

  testWidgets('a display that was never ready is said at once', (t) async {
    await _card(t, _looking());
    expect(_connect, findsNothing);
    expect(_refresh, findsOneWidget);
    await t.pumpWidget(const SizedBox());
  });

  testWidgets('what needs the user is said at once', (t) async {
    final calls = await _card(t, _vm());
    for (final state in [
      StreamPreparation.recovery,
      StreamPreparation.restart,
      StreamPreparation.configuration,
      StreamPreparation.locked,
    ]) {
      await _shell(t, _vm(), calls);
      await t.pump();
      expect(_connect, findsOneWidget);
      await _shell(t, _looking(state), calls);
      await t.pump();
      expect(_connect, findsNothing, reason: state.name);
    }
    // Also when it follows a moment that has not run out.
    await _shell(t, _vm(), calls);
    await _shell(t, _looking(), calls);
    await t.pump();
    expect(_connect, findsOneWidget);
    await _shell(t, _looking(StreamPreparation.recovery), calls);
    await t.pump();
    expect(_connect, findsNothing);
    await t.pumpWidget(const SizedBox());
  });

  test('a Host that went away is no such moment', () {
    final gone = _vm(ready: false, hostOnline: false);
    expect(DisplayMoments.looking(gone), isFalse);
    expect(
      DesktopReadiness.of(gone, displayMoment: true).phase,
      TilePhase.attention,
    );
  });

  test('the first minutes of a Host keep a ready card as well', () {
    final looking = _vm(
      ready: false,
      preparation: StreamPreparation.display,
      vmState: 'preparing',
      reason: 'display_preparing',
    );
    expect(DesktopReadiness.of(looking).phase, TilePhase.waiting);
    final moment = DesktopReadiness.of(looking, displayMoment: true);
    expect(moment.phase, TilePhase.ready);
    expect(moment.settling, isTrue);
    expect(moment.canStream, isFalse);
  });

  test('an open Console neither begins nor ends a moment', () {
    var ends = 0;
    final moments = DisplayMoments(() => ends++);
    addTearDown(moments.dispose);
    // The display is taken and not being changed (1.2.118); the Host reports
    // that it cannot stream, for as long as the Console is open.
    final held = _vm(
      ready: false,
      preparation: StreamPreparation.checking,
      consoleInUse: true,
      display: VirtualDisplayState.fromJson(const {
        'supported': false,
        'activeCount': null,
        'stale': true,
        'busy': true,
        'changing': null,
      }),
    );
    moments.listed([_vm()]);
    moments.listed([held]);
    expect(moments.holds(_id), isFalse);
    // Closed again: the card was ready before it, and is so in a moment.
    moments.listed([_looking(StreamPreparation.checking)]);
    expect(moments.holds(_id), isTrue);
    moments.listed(const []);
    expect(ends, 0);
  });

  test('a changing number of monitors neither begins nor ends a moment', () {
    var ends = 0;
    final moments = DisplayMoments(() => ends++);
    addTearDown(moments.dispose);
    moments.listed([_vm()]);
    moments.listed([
      _vm(
        ready: false,
        display: const VirtualDisplayState(
          supported: true,
          activeCount: 1,
          stale: false,
          busy: true,
        ),
      ),
    ]);
    expect(moments.holds(_id), isFalse);
    moments.listed([_looking()]);
    expect(moments.holds(_id), isTrue);
    moments.listed(const []);
    expect(moments.holds(_id), isFalse);
    expect(ends, 0);
  });
}
