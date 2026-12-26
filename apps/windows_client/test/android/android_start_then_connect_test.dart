// 켜고 연결 on the phone: one question powers a desktop on and connects as soon
// as it is ready; 켜기 beside it only powers it on. The real AndroidVdiApp over
// a fake server.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';

import 'android_launcher_test.dart' show FakeBroker, MemoryStore, mainButton;

const _id = 'pve-149';

BrokerDesktop _desktop(
  String vmState, {
  String? reason,
  bool host = false,
  StreamPreparation? preparation,
}) => BrokerDesktop(
  id: _id,
  name: 'Dev-VM',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: vmState == 'off'
      ? 'powered_off'
      : host
      ? 'online'
      : 'host_offline',
  canConnect: vmState == 'ready',
  canStream: vmState == 'ready',
  hostConnected: host,
  interactiveSession: vmState == 'ready',
  virtualDisplayReady: vmState == 'ready',
  streamPreparation: preparation,
  vmState: vmState,
  vmStateReason: reason,
  power: BrokerPowerSnapshot(
    state: vmState == 'off' ? 'stopped' : 'running',
    stale: false,
  ),
  display: VirtualDisplayState(
    supported: true,
    activeCount: 1,
    stale: false,
    checkedAt: DateTime.now(),
  ),
  monitors: const [RemoteMonitor(id: '0', width: 1920, height: 1080)],
);

class _Broker extends FakeBroker {
  _Broker() : super([_desktop('off')]);
  String exit = 'OK';
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    calls.add('power:$action');
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      task: BrokerPowerTask(
        id: '12345678-1234-1234-1234-123456789012',
        desktopId: desktopId,
        action: action,
        status: 'stopped',
        exitStatus: exit,
      ),
    );
  }
}

class _Phone {
  final api = _Broker();
  DateTime now = DateTime.now();
  List<String> get powers =>
      api.calls.where((call) => call.startsWith('power:')).toList();
  int get connects => api.calls.where((call) => call == 'connect').length;

  Future<void> mount(WidgetTester t, {Size size = const Size(360, 800)}) async {
    t.view.physicalSize = size * 3;
    t.view.devicePixelRatio = 3;
    addTearDown(t.view.reset);
    MemoryStore(
      origin: 'https://fixture.invalid',
      username: 'tester',
      prefs: {'launcher.view': 'cards'},
    ).install();
    await t.pumpWidget(AndroidVdiApp(apiFactory: (_) => api, clock: () => now));
    await t.pumpAndSettle();
    await t.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
    final login = find.byKey(const Key('login-submit'));
    await t.ensureVisible(login);
    await t.tap(login);
    await t.pumpAndSettle();
  }

  /// Presses 켜기 on the card and [key] in its question.
  Future<void> answer(WidgetTester t, String key) async {
    await t.ensureVisible(mainButton(_id));
    await t.tap(mainButton(_id));
    await t.pump(const Duration(milliseconds: 350));
    await t.tap(find.byKey(Key('$key-$_id')));
    await seconds(t, 1);
  }

  /// Time passes, and with it the readings of the list.
  Future<void> seconds(WidgetTester t, int count) async {
    for (var i = 0; i < count; i++) {
      now = now.add(const Duration(seconds: 1));
      await t.pump(const Duration(seconds: 1));
    }
    await t.pump(const Duration(milliseconds: 100));
  }

  Future<void> close(WidgetTester t) async {
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }
}

final _waiting = find.byKey(const Key('cancel-start-$_id'));

void main() {
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      (_) async => null,
    );
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      null,
    );
    messenger.setMockMethodCallHandler(AndroidStore.channel, null);
    messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
  });

  testWidgets(
    '켜고 연결 powers on once and connects once when Windows is ready, without a second question',
    (t) async {
      final phone = _Phone();
      await phone.mount(t);
      expect(find.text('켜고 연결'), findsNothing, reason: 'the card says 켜기');
      phone.api.inventory = [
        _desktop('windows_starting', reason: 'booting'),
      ];
      await phone.answer(t, 'confirm-power-connect');
      expect(phone.powers, ['power:start']);
      expect(_waiting, findsOneWidget);
      await phone.seconds(t, 30);
      expect(_waiting, findsOneWidget);
      phone.api.inventory = [
        _desktop(
          'preparing',
          reason: 'windows_login',
          host: true,
          preparation: StreamPreparation.login,
        ),
      ];
      await phone.seconds(t, startNeedsPersonSeconds + 10);
      expect(_waiting, findsOneWidget, reason: 'an ordinary step of a boot');
      expect(phone.connects, 0);
      phone.api.inventory = [_desktop('ready', host: true)];
      await phone.seconds(t, 4);
      expect(find.byKey(const Key('connect-confirm-dialog')), findsNothing);
      expect(phone.connects, 1);
      expect(find.byType(AndroidRemoteView), findsOneWidget);
      expect(phone.powers, hasLength(1));
      await phone.close(t);
    },
  );

  testWidgets('켜기 alone never connects', (t) async {
    final phone = _Phone();
    await phone.mount(t);
    phone.api.inventory = [_desktop('ready', host: true)];
    await phone.answer(t, 'confirm-power-start');
    expect(phone.powers, ['power:start']);
    expect(_waiting, findsNothing);
    await phone.seconds(t, 20);
    expect(phone.connects, 0);
    expect(find.byType(AndroidRemoteView), findsNothing);
    await phone.close(t);
  });

  testWidgets('A start that fails ends the wait and says why', (t) async {
    final phone = _Phone();
    await phone.mount(t);
    phone.api.exit = 'graphics_card_refused';
    await phone.answer(t, 'confirm-power-connect');
    expect(_waiting, findsNothing);
    expect(find.byType(SnackBar), findsOneWidget);
    phone.api.inventory = [_desktop('ready', host: true)];
    await phone.seconds(t, 20);
    expect(phone.connects, 0);
    await phone.close(t);
  });

  testWidgets(
    'A desktop that needs a person stops the wait after some seconds and says what to do',
    (t) async {
      final phone = _Phone();
      await phone.mount(t);
      phone.api.inventory = [
        _desktop(
          'host_wait',
          reason: 'host_preparing',
          host: true,
          preparation: StreamPreparation.locked,
        ),
      ];
      await phone.answer(t, 'confirm-power-connect');
      await phone.seconds(t, startNeedsPersonSeconds - 5);
      expect(_waiting, findsOneWidget);
      await phone.seconds(t, 10);
      expect(_waiting, findsNothing);
      expect(find.byKey(const Key('attention-$_id')), findsOneWidget);
      expect(find.text('Windows가 잠겨 있어요'), findsWidgets);
      phone.api.inventory = [_desktop('ready', host: true)];
      await phone.seconds(t, 20);
      expect(phone.connects, 0);
      await phone.close(t);
    },
  );

  testWidgets(
    'Ready while another app is in front: it connects on the way back, not behind it',
    (t) async {
      final phone = _Phone();
      await phone.mount(t);
      phone.api.inventory = [
        _desktop('windows_starting', reason: 'booting'),
      ];
      await phone.answer(t, 'confirm-power-connect');
      for (final state in [
        AppLifecycleState.inactive,
        AppLifecycleState.hidden,
        AppLifecycleState.paused,
      ]) {
        t.binding.handleAppLifecycleStateChanged(state);
      }
      phone.api.inventory = [_desktop('ready', host: true)];
      await phone.seconds(t, 60);
      expect(phone.connects, 0);
      for (final state in [
        AppLifecycleState.hidden,
        AppLifecycleState.inactive,
        AppLifecycleState.resumed,
      ]) {
        t.binding.handleAppLifecycleStateChanged(state);
      }
      await phone.seconds(t, 5);
      expect(phone.connects, 1);
      await phone.close(t);
    },
  );

  for (final (width, english) in [
    (320.0, false),
    (360.0, false),
    (360.0, true),
  ]) {
    testWidgets(
      'The question fits a phone ${width.round()} dp wide in ${english ? 'English' : 'Korean'}: every button whole, the main one on top or at the end',
      (t) async {
        if (english) {
          // Back to Korean in the next test's setUp (flutter_test_config).
          AppLanguageController.debugSystemLanguage = 'en';
          AppLanguageController.instance.debugReset();
        }
        final phone = _Phone();
        await phone.mount(t, size: Size(width, 700));
        await t.ensureVisible(mainButton(_id));
        await t.tap(mainButton(_id));
        await t.pump(const Duration(milliseconds: 350));
        final cancel = t.getRect(
          find.byKey(const Key('cancel-power-start-$_id')),
        );
        final only = t.getRect(
          find.byKey(const Key('confirm-power-start-$_id')),
        );
        final connect = t.getRect(
          find.byKey(const Key('confirm-power-connect-$_id')),
        );
        expect(
          find.text(english ? 'Start and connect' : '켜고 연결'),
          findsOneWidget,
        );
        for (final rect in [cancel, only, connect]) {
          expect(rect.left, greaterThanOrEqualTo(0));
          expect(rect.right, lessThanOrEqualTo(width));
          expect(rect.height, greaterThanOrEqualTo(44));
        }
        expect(
          connect.top < only.top && only.top < cancel.top ||
              cancel.right < only.left && only.right < connect.left,
          isTrue,
          reason: '$cancel $only $connect',
        );
        expect(t.takeException(), isNull);
        await phone.close(t);
      },
    );
  }
}
