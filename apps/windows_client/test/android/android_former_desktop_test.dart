// A machine that changes its kind has a new id, and the one it had as
// `formerId` (test/former_desktop_test.dart says more). On the phone: a
// shortcut put on the home screen before, and what is open while it happens.
// The real Android app over a fake broker and a fake of AndroidShortcuts.kt.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_shortcuts.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;

import '../helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'android_launcher_test.dart' show FakeBroker, mainButton;

const _server = 'https://fixture.invalid';
const _pc = 'pc-00000000-0000-4000-8000-000000000001';
const _vm = 'pve-10000000101';

BrokerDesktop _desktop(
  String id, {
  String? formerId,
  String name = '개발',
  bool on = true,
}) => BrokerDesktop(
  id: id,
  name: name,
  kind: id.startsWith('pc-') ? 'pc' : 'vm',
  description: '',
  os: 'Windows',
  status: on ? 'online' : 'powered_off',
  canConnect: on,
  canStream: on,
  hostConnected: on,
  interactiveSession: on,
  virtualDisplayReady: on,
  localPcApproved: id.startsWith('pc-'),
  formerId: formerId,
  power: BrokerPowerSnapshot(state: on ? 'running' : 'stopped', stale: false),
  display: VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
    checkedAt: DateTime.now(),
  ),
  monitors: const [RemoteMonitor(id: '0', width: 1920, height: 1080)],
);

class _Broker extends FakeBroker {
  _Broker(super.inventory);
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    calls.add('power:$desktopId:$action');
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      task: BrokerPowerTask(
        id: '12345678-1234-1234-1234-123456789012',
        desktopId: desktopId,
        action: action,
        status: 'stopped',
        exitStatus: 'OK',
      ),
    );
  }
}

final _question = find.byKey(const Key('connect-confirm-dialog'));

void main() {
  final channels = [
    const MethodChannel('multitap/pen-input'),
    AndroidStore.channel,
    AndroidShortcuts.channel,
    AndroidSessionKeepalive.channel,
  ];
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channels[0], (_) async => null);
    messenger.setMockMethodCallHandler(
      AndroidStore.channel,
      (call) async => switch (call.method) {
        'origin' => _server,
        'preferences' => {'launcher.view': 'cards'},
        'login' => {'username': 'tester', 'password': null},
        _ => null,
      },
    );
    messenger.setMockMethodCallHandler(
      AndroidShortcuts.channel,
      (call) async =>
          call.method == 'start' ? {'canPin': true, 'chosen': null} : null,
    );
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    for (final channel in channels) {
      messenger.setMockMethodCallHandler(channel, null);
    }
  });

  Future<void> settle(WidgetTester t) async {
    for (var n = 0; n < 8; n++) {
      await t.pump(const Duration(milliseconds: 100));
    }
  }

  void phone(
    String name,
    List<BrokerDesktop> desktops,
    Future<void> Function(WidgetTester t, _Broker api) body,
  ) => testWidgets(name, (t) async {
    final api = _Broker(desktops);
    t.view.physicalSize = const Size(1080, 2400);
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    try {
      await t.pumpWidget(AndroidVdiApp(apiFactory: (_) => api));
      await t.pumpAndSettle();
      await t.enterText(
        find.byKey(const Key('sign-in-password')),
        'synthetic',
      );
      final login = find.byKey(const Key('login-submit'));
      await t.ensureVisible(login);
      await t.tap(login);
      await t.pumpAndSettle();
      await body(t, api);
      expect(t.takeException(), isNull);
    } finally {
      await t.pumpWidget(const SizedBox.shrink());
      await t.pump(const Duration(seconds: 5));
    }
  });

  /// The person taps the shortcut that was made for [id].
  Future<void> shortcut(WidgetTester t, String id) async {
    await t.binding.defaultBinaryMessenger.handlePlatformMessage(
      AndroidShortcuts.channel.name,
      const StandardMethodCodec().encodeMethodCall(
        MethodCall('chosen', HomeShortcut.of(Uri.parse(_server), id, '').id),
      ),
      (_) {},
    );
    await settle(t);
  }

  Future<void> connected(WidgetTester t, _Broker api) async {
    for (var n = 0; n < 40 && !api.calls.contains('connect'); n++) {
      await t.pump(const Duration(milliseconds: 50));
    }
    await settle(t);
  }

  phone('a shortcut from before the change opens the desktop it became', [
    _desktop(_vm, formerId: _pc),
    _desktop('pve-7', name: '다른 것'),
  ], (t, api) async {
    await shortcut(t, _pc);
    expect(_question, findsOneWidget);
    expect(api.calls, isNot(contains('connect')));
    await acceptStreamConnect(t, _vm);
    await connected(t, api);
    expect(
      t.widget<AndroidRemoteView>(find.byType(AndroidRemoteView)).desktopId,
      _vm,
    );
  });

  phone('a shortcut chosen just as it changes is asked about with the list '
      'that is read then', [_desktop(_pc)], (t, api) async {
    api.inventory = [_desktop(_vm, formerId: _pc)];
    await shortcut(t, _pc);
    expect(find.byKey(const Key('confirm-connect-$_vm')), findsOneWidget);
  });

  phone('a shortcut of a desktop that is listed means that one', [
    _desktop(_vm, formerId: _pc),
    _desktop(_pc, name: '복원됨'),
  ], (t, api) async {
    await shortcut(t, _pc);
    expect(find.byKey(const Key('confirm-connect-$_pc')), findsOneWidget);
  });

  phone('a shortcut that two desktops claim opens neither', [
    _desktop('pve-8', formerId: _pc),
    _desktop('pve-9', formerId: _pc),
  ], (t, api) async {
    await shortcut(t, _pc);
    expect(_question, findsNothing);
    expect(find.text('목록에 없는 데스크톱이에요'), findsOneWidget);
  });

  phone('details that are open go on with the desktop', [_desktop(_pc)], (
    t,
    api,
  ) async {
    await t.ensureVisible(find.byKey(const Key('desktop-more-$_pc')));
    await t.tap(find.byKey(const Key('desktop-more-$_pc')));
    await t.pumpAndSettle();
    api.inventory = [_desktop(_vm, formerId: _pc, name: '새 이름')];
    await t.ensureVisible(find.byKey(const Key('details-$_pc')));
    await t.tap(find.byKey(const Key('details-$_pc')));
    await t.pumpAndSettle();
    final dialog = find.byKey(const Key('readiness-dialog'));
    expect(dialog, findsOneWidget);
    expect(
      find.descendant(of: dialog, matching: find.textContaining('새 이름')),
      findsWidgets,
    );
    expect(find.byKey(const Key('card-$_pc')), findsNothing);
  });

  phone('a wait to connect ends with the id it was for, and the list is not '
      'read again and again for it', [_desktop('pve-101', on: false)], (
    t,
    api,
  ) async {
    await t.ensureVisible(mainButton('pve-101'));
    await t.tap(mainButton('pve-101'));
    await t.pump(const Duration(milliseconds: 350));
    await t.tap(find.byKey(const Key('confirm-power-connect-pve-101')));
    await t.pump(const Duration(seconds: 1));
    expect(find.byKey(const Key('cancel-start-pve-101')), findsOneWidget);
    api.inventory = [_desktop(_pc, formerId: 'pve-101')];
    for (var n = 0; n < 10; n++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect(mainButton(_pc), findsOneWidget);
    expect(find.byKey(const Key('cancel-start-$_pc')), findsNothing);
    final reads = api.calls.where((call) => call == 'desktops').length;
    for (var n = 0; n < 9; n++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect(
      api.calls.where((call) => call == 'desktops').length - reads,
      lessThan(3),
    );
    expect(api.calls.where((call) => call.startsWith('power:')), [
      'power:pve-101:start',
    ]);
    expect(api.calls, isNot(contains('connect')));
  });
}
