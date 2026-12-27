// PRIVATE universal-confirmation RED. Actual WorkspaceShell, fake boundaries.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart' show SessionWindowOpenResult;
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_cleanup.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/stream_settings_dialog.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'session_recovery_test.dart' show mockPresentation;

DesktopMachine _machine({bool pending = false, bool off = false}) => DesktopMachine(
  id: 'qa', name: 'Dev-VM', description: '', kind: MachineKind.vm,
  status: off ? MachineStatus.poweredOff : MachineStatus.ready,
  specification: 'Windows', accent: Colors.blue, hostOnline: !off,
  interactiveSession: !off, virtualDisplayReady: !off,
  powerState: off ? 'stopped' : 'running', powerStale: false,
  sessionCleanup: pending ? SessionCleanupState(pending: true, phase: 'pending',
    checkedAt: DateTime.now()) : const SessionCleanupState(),
);

class _Fixture {
  _Fixture({this.detached = true, bool pending = false, bool off = false})
      : machines = [_machine(pending: pending, off: off)];
  final bool detached;
  List<DesktopMachine> machines;
  String server = 'https://fixture.invalid', account = 'account-a';
  final changed = ValueNotifier(0);
  int opens = 0, connects = 0, looks = 0;
  /// Whether this desktop's window is open and connected (null: no runner).
  Future<bool> Function()? stands;
  SessionDisplayMode? openedMode;
  final prepared = <String?>[];
  final refused = <(String, int)>[];
  DesktopChoice? choice;
  Future<RemoteSession> connect(String id, {StreamOptions options = const StreamOptions()}) async {
    connects++;
    throw const BrokerException('host_unavailable');
  }
  Future<SessionWindowOpenResult?> open(DesktopMachine machine, SessionDisplayMode mode, StreamOptions options) async {
    opens++;
    openedMode = mode;
    return null;
  }
  Future<void> mount(WidgetTester t) async {
    t.view.physicalSize = const Size(1440, 1000);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    mockPresentation();
    await t.pumpWidget(MaterialApp(theme: buildAppTheme(),
      home: ValueListenableBuilder<int>(valueListenable: changed,
        builder: (_, value, _) => WorkspaceShell(
          displayName: 'tester', guideAccountKey: account, serverOrigin: server,
          onSignOut: () {}, onRefresh: () {}, machines: machines,
          localMonitors: 1, onConnect: connect,
          onOpenWindow: detached ? open : null,
          onPrepareWindow: (machine) => prepared.add(machine?.id),
          onShowWindow: stands == null ? null : (machine) {
            looks++;
            return stands!();
          },
          onConnectRefused: (id, reason) => refused.add((id, reason)),
          desktopChoice: choice,
        ),
      ),
    ));
    await t.pumpAndSettle();
  }
  Future<void> enter(WidgetTester t, String entry) async {
    if (entry == 'fullscreen' || entry == 'quality') {
      await t.tap(find.byKey(const Key('stream-modes-qa')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(Key(entry == 'fullscreen' ? 'stream-mode-fullscreen' : 'stream-settings-qa')));
      await t.pumpAndSettle();
      if (entry == 'quality') {
        expect(find.byType(StreamSettingsDialog), findsOneWidget);
        await t.tap(find.byKey(const Key('apply-stream-settings')));
      }
    } else {
      await t.tap(find.byKey(const Key('open-qa')));
    }
    // A queued cleanup progress indicator need not settle.
    await t.pump(const Duration(milliseconds: 350));
  }
  Future<void> close(WidgetTester t) async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pumpAndSettle();
    changed.dispose();
  }
}

void main() {
  for (final entry in ['card-detached', 'card-inline', 'fullscreen', 'quality', 'queued']) {
    testWidgets('Windows $entry fresh Connect asks before any launch or reservation', (t) async {
      final f = _Fixture(detached: entry != 'card-inline', pending: entry == 'queued');
      try {
        await f.mount(t);
        await f.enter(t, entry);
        final dialog = find.byKey(const Key('connect-confirm-dialog'));
        expect(dialog, findsOneWidget, reason: 'Idle and occupied fresh stream intents both require the first question');
        expect(find.text('Dev-VM에 연결할까요?'), findsOneWidget);
        expect((f.opens, f.connects), (0, 0));
        expect(find.byKey(const Key('cancel-start-qa')), findsNothing);
        await t.tap(find.byKey(const Key('cancel-connect-qa')));
        await t.pump();
        await t.pump(const Duration(milliseconds: 350));
        await t.pump();
        expect(dialog, findsNothing);
        expect((f.opens, f.connects), (0, 0));
        expect(find.byKey(const Key('cancel-start-qa')), findsNothing);
        await f.enter(t, entry);
        await acceptStreamConnect(t, 'qa');
        if (entry == 'queued') {
          expect((f.opens, f.connects), (0, 0));
          expect(find.byKey(const Key('cancel-start-qa')), findsOneWidget);
          f.machines = [_machine()];
          f.changed.value++;
          await t.pump();
          await t.pump(const Duration(milliseconds: 350));
        }
        await t.pump(const Duration(milliseconds: 350));
        expect((f.opens, f.connects), entry == 'card-inline' ? (0, 1) : (1, 0));
        expect(dialog, findsNothing, reason: 'Accepted queued fulfillment and continuation do not ask twice');
        if (entry == 'fullscreen') expect(f.openedMode, SessionDisplayMode.fullscreen);
      } finally { await f.close(t); }
    });
  }

  testWidgets('a desktop whose window is open and connected comes forward: nothing is asked and nothing is opened', (t) async {
    final looked = Completer<bool>();
    final f = _Fixture()..stands = () => looked.future;
    final dialog = find.byKey(const Key('connect-confirm-dialog'));
    try {
      await f.mount(t);
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pump(const Duration(milliseconds: 350));
      // A second press while the runner looks does not look again.
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pump(const Duration(milliseconds: 350));
      expect((f.looks, f.opens, f.connects), (1, 0, 0));
      looked.complete(true);
      await t.pumpAndSettle();
      expect(dialog, findsNothing);
      expect((f.looks, f.opens, f.connects, f.prepared.length, f.refused.length), (1, 0, 0, 0, 0));
      // Closed, or its connection over: the question as ever, and it opens.
      f.stands = () async => false;
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pump(const Duration(milliseconds: 350));
      expect(dialog, findsOneWidget);
      await acceptStreamConnect(t, 'qa');
      expect((f.looks, f.opens, f.connects), (2, 1, 0));
    } finally { await f.close(t); }
  });

  testWidgets('a desktop that is not ready any more when the question is answered: said, and recorded', (t) async {
    final f = _Fixture();
    try {
      await f.mount(t);
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pumpAndSettle();
      f.machines = [_machine(off: true)];
      f.changed.value++;
      await t.pump();
      expect(f.refused, isEmpty);
      await t.tap(find.byKey(const Key('confirm-connect-qa')));
      await t.pumpAndSettle();
      expect((f.opens, f.connects), (0, 0));
      expect(find.text('연결 준비 상태가 바뀌었어요. 목록을 다시 확인하세요.'), findsOneWidget);
      expect(f.refused, [('qa', 4)]);
    } finally { await f.close(t); }
  });

  testWidgets('a choice in the tray menu starts once; the one from before this screen came does not', (t) async {
    final f = _Fixture()..choice = (id: 'qa', serial: 1);
    final dialog = find.byKey(const Key('connect-confirm-dialog'));
    Future<void> build() async {
      f.changed.value++;
      await t.pumpAndSettle();
    }
    try {
      await f.mount(t);
      expect(dialog, findsNothing);
      f.choice = (id: 'qa', serial: 2);
      await build();
      expect(dialog, findsOneWidget);
      await t.tap(find.byKey(const Key('cancel-connect-qa')));
      await t.pumpAndSettle();
      await build();
      expect(dialog, findsNothing, reason: 'the same choice, only the list is new');
      f.choice = (id: 'qa', serial: 3);
      await build();
      expect(dialog, findsOneWidget);
      await acceptStreamConnect(t, 'qa');
      expect((f.opens, f.connects, f.refused.length), (1, 0, 0));
      // With another window over the list it is said, and nothing opens.
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('stream-modes-qa')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('stream-settings-qa')));
      await t.pumpAndSettle();
      expect(find.byType(StreamSettingsDialog), findsOneWidget);
      f.choice = (id: 'qa', serial: 4);
      await build();
      expect(dialog, findsNothing);
      expect(find.text('열려 있는 창을 닫고 다시 골라 주세요'), findsOneWidget);
      expect(f.refused, [('qa', 1)]);
    } finally { await f.close(t); }
  });

  testWidgets('the window is made ahead only while the question waits, and goes away with a no', (t) async {
    final f = _Fixture();
    try {
      await f.mount(t);
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pump();
      await t.pump(prepareWindowAfter - const Duration(milliseconds: 1));
      expect(f.prepared, isEmpty, reason: 'the question comes up first');
      await t.pump(const Duration(milliseconds: 1));
      expect(f.prepared, ['qa']);
      expect((f.opens, f.connects), (0, 0));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('cancel-connect-qa')));
      await t.pumpAndSettle();
      expect(f.prepared, ['qa', null]);
      expect((f.opens, f.connects), (0, 0));

      await f.enter(t, 'card-detached');
      await acceptStreamConnect(t, 'qa');
      await t.pump(const Duration(milliseconds: 350));
      // After the window has opened there is nothing left to take away.
      expect(f.prepared, ['qa', null, 'qa', null]);
      expect((f.opens, f.connects), (1, 0));
    } finally { await f.close(t); }
  });

  testWidgets('an answer given at once makes nothing ahead', (t) async {
    final f = _Fixture();
    try {
      await f.mount(t);
      await t.tap(find.byKey(const Key('open-qa')));
      await t.pump();
      await t.pump(const Duration(milliseconds: 200));
      await t.tap(find.byKey(const Key('confirm-connect-qa')));
      await t.pump();
      await t.pump(const Duration(milliseconds: 350));
      await t.pump(const Duration(seconds: 1));
      expect(f.prepared, isEmpty);
      expect((f.opens, f.connects), (1, 0));
    } finally { await f.close(t); }
  });

  testWidgets('no window is made ahead inside this one or behind a pending cleanup', (t) async {
    for (final f in [_Fixture(detached: false), _Fixture(pending: true)]) {
      try {
        await f.mount(t);
        await f.enter(t, 'card-detached');
        expect(find.byKey(const Key('connect-confirm-dialog')), findsOneWidget);
        await t.pump(const Duration(seconds: 1));
        expect(f.prepared, isEmpty);
        await t.tap(find.byKey(const Key('cancel-connect-qa')));
        await t.pump(const Duration(milliseconds: 350));
      } finally { await f.close(t); }
    }
  });

  testWidgets('Windows pending confirmation cannot survive an owner/origin round trip', (t) async {
    final f = _Fixture();
    try {
      await f.mount(t);
      await f.enter(t, 'card-detached');
      expect(find.byKey(const Key('connect-confirm-dialog')), findsOneWidget);
      f.server = 'https://other.invalid'; f.account = 'account-b'; f.changed.value++;
      await t.pump();
      f.server = 'https://fixture.invalid'; f.account = 'account-a'; f.changed.value++;
      await t.pump();
      await acceptStreamConnect(t, 'qa');
      expect((f.opens, f.connects), (0, 0));
    } finally { await f.close(t); }
  });

  testWidgets('Windows stopped target has no stream dispatch or streaming question', (t) async {
    final f = _Fixture(off: true);
    try {
      await f.mount(t);
      expect(find.byKey(const Key('open-qa')), findsNothing);
      expect(find.byKey(const Key('connect-confirm-dialog')), findsNothing);
      expect((f.opens, f.connects), (0, 0));
    } finally { await f.close(t); }
  });
}
