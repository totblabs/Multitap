// A VM whose Proxmox the server does not use now, on the phone: connected to
// like any other, without power and without Console, and the reason where
// somebody looks for it (test/without_proxmox_test.dart says more, and has what
// the readiness makes of it). The real Android app over a fake broker.
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart' show RenderParagraph;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';

import '../helpers/both_devices.dart' show loadProductFonts;
import '../helpers/stream_connect_consent.dart' show acceptStreamConnect;
import '../without_proxmox_test.dart'
    show
        listed,
        powerOrConsole,
        proxmoxOff,
        withoutAsk,
        withoutBoth,
        withoutProxmoxJson,
        withoutWhy;
import 'android_launcher_test.dart' show FakeBroker, mainButton;

const _vm = 'pve-101';

class _Broker extends FakeBroker implements ConsoleWebViewBrokerApi {
  _Broker(super.inventory);
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    calls.add('power:$action');
    throw const BrokerException(proxmoxOff, 409);
  }

  @override
  Future<BrokerConsoleWebViewGrant> createConsoleWebView(
    String token,
    String desktopId,
  ) async {
    calls.add('console');
    throw const BrokerException(proxmoxOff, 409);
  }

  @override
  Future<void> closeConsoleWebViews(
    String token,
    String desktopId, {
    String? ownerId,
  }) async {}
}

void main() {
  final channels = [
    const MethodChannel('multitap/pen-input'),
    AndroidStore.channel,
    AndroidSessionKeepalive.channel,
  ];
  final messenger =
      TestWidgetsFlutterBinding.ensureInitialized().defaultBinaryMessenger;
  setUp(() {
    messenger.setMockMethodCallHandler(channels[0], (_) async => null);
    messenger.setMockMethodCallHandler(
      AndroidStore.channel,
      (call) async => switch (call.method) {
        'origin' => 'https://fixture.invalid',
        'preferences' => {'launcher.view': 'cards'},
        'login' => {'username': 'tester', 'password': null},
        _ => null,
      },
    );
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    for (final channel in channels) {
      messenger.setMockMethodCallHandler(channel, null);
    }
  });

  final off = withoutProxmoxJson(), on = withoutProxmoxJson(off: false);

  void phone(
    String name,
    List<Map<String, dynamic>> desktops,
    Future<void> Function(WidgetTester t, _Broker api) body,
  ) => testWidgets(name, (t) async {
    await loadProductFonts();
    final api = _Broker([for (final json in desktops) listed(json)]);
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

  Future<void> tap(WidgetTester t, String key) async {
    await t.ensureVisible(find.byKey(Key(key)));
    await t.tap(find.byKey(Key(key)));
    await t.pumpAndSettle();
  }

  phone('has neither power nor Console, in no menu of it', [off], (
    t,
    api,
  ) async {
    expect(powerOrConsole, findsNothing);
    final modes = find.byKey(const Key('stream-modes-$_vm'));
    if (modes.evaluate().isNotEmpty) {
      await tap(t, 'stream-modes-$_vm');
      expect(powerOrConsole, findsNothing);
      await t.binding.handlePopRoute();
      await t.pumpAndSettle();
    }
    await tap(t, 'desktop-more-$_vm');
    expect(powerOrConsole, findsNothing);
    await tap(t, 'details-$_vm');
    expect(
      find.descendant(
        of: find.byKey(const Key('readiness-dialog')),
        matching: find.text('켜짐 · $withoutBoth'),
      ),
      findsOneWidget,
    );
    expect(powerOrConsole, findsNothing);
  });

  phone('of any other VM keeps both', [on], (t, api) async {
    await tap(t, 'stream-modes-$_vm');
    expect(find.byKey(const Key('emergency-console-$_vm')), findsOneWidget);
    await t.binding.handlePopRoute();
    await t.pumpAndSettle();
    await tap(t, 'desktop-power-$_vm');
    expect(find.byKey(const Key('power-reboot-$_vm')), findsOneWidget);
  });

  phone('connects, and the remote view knows that there is no Console', [off], (
    t,
    api,
  ) async {
    await t.ensureVisible(mainButton(_vm));
    await t.tap(mainButton(_vm));
    await acceptStreamConnect(t, _vm);
    for (var n = 0; n < 40 && !api.calls.contains('connect'); n++) {
      await t.pump(const Duration(milliseconds: 50));
    }
    expect(api.calls, contains('connect'));
    final view = t.widget<AndroidRemoteView>(find.byType(AndroidRemoteView));
    expect((view.desktopId, view.noConsole, view.localPc), (_vm, true, false));
  });

  phone('says on one line of the card whom to ask when its Host is away, and '
      'why in the details', [withoutProxmoxJson(host: false)], (t, api) async {
    final line = find.text(withoutAsk);
    expect(line, findsOneWidget);
    final paragraph = t.renderObject<RenderParagraph>(
      find.descendant(of: line, matching: find.byType(RichText)),
    );
    expect(paragraph.didExceedMaxLines, isFalse);
    expect(powerOrConsole, findsNothing);
    await tap(t, 'desktop-more-$_vm');
    expect(powerOrConsole, findsNothing);
    await tap(t, 'details-$_vm');
    final dialog = find.byKey(const Key('readiness-dialog'));
    for (final text in [withoutWhy, withoutAsk]) {
      expect(
        find.descendant(of: dialog, matching: find.textContaining(text)),
        findsOneWidget,
      );
    }
    for (final action in ['start', 'reboot', 'console']) {
      expect(find.byKey(Key('readiness-action-$action')), findsNothing);
    }
  });

  // The list a moment old: it still offers what the server refuses now.
  phone('a power press the server refuses is told in the sentence', [on], (
    t,
    api,
  ) async {
    await tap(t, 'desktop-power-$_vm');
    await tap(t, 'power-reboot-$_vm');
    await tap(t, 'confirm-power-reboot-$_vm');
    expect(api.calls, contains('power:reboot'));
    expect(find.textContaining(withoutBoth), findsOneWidget);
    expect(find.textContaining(proxmoxOff), findsNothing);
  });

  phone('a Console press reads the list first, and asks the server for none', [
    on,
  ], (t, api) async {
    api.inventory = [listed(off)];
    await tap(t, 'stream-modes-$_vm');
    await tap(t, 'emergency-console-$_vm');
    await tap(t, 'confirm-console-$_vm');
    expect(api.calls, isNot(contains('console')));
    expect(find.textContaining(withoutBoth), findsOneWidget);
  });

  phone('a Console the server itself refuses is told the same', [on], (
    t,
    api,
  ) async {
    await tap(t, 'stream-modes-$_vm');
    await tap(t, 'emergency-console-$_vm');
    await tap(t, 'confirm-console-$_vm');
    expect(api.calls, contains('console'));
    expect(find.textContaining(withoutBoth), findsOneWidget);
  });
}
