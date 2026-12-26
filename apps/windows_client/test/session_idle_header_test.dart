import 'dart:async';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_launcher.dart';
import 'package:multitap_client/data/session_activity.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/workspace_header.dart';

/// The header's auto sign-out (SessionIdleHeader) in both launchers' headers.
class _Activity extends SessionActivity {
  bool enabled = true, writable = true, pending = false;
  Duration? left = const Duration(minutes: 29, seconds: 43);
  String? error, terminal;
  final asked = <bool>[];
  Completer<void>? response;

  @override
  bool get idleSupported => true;
  @override
  bool get idleEnabled => enabled;
  @override
  bool get canChangeIdle => writable && terminal == null;
  @override
  bool get idleChangePending => pending;
  @override
  String? get idleChangeError => error;
  @override
  String? get reason => terminal;
  @override
  Duration? get remaining => enabled ? left : null;

  void changed() => notifyListeners();

  @override
  Future<void> setIdleEnabled(bool value) async {
    asked.add(value);
    pending = true;
    error = null;
    notifyListeners();
    try {
      await response?.future;
      enabled = value;
    } catch (_) {
      error = '자동 로그아웃 설정을 변경하지 못했어요. 잠시 후 다시 시도하세요.';
    } finally {
      pending = false;
      notifyListeners();
    }
  }
}

Finder _key(String value) => find.byKey(Key(value));

Future<GlobalKey> _show(
  WidgetTester t,
  _Activity activity, {
  required Size size,
  bool phone = false,
  bool dark = true,
}) async {
  t.view.physicalSize = size;
  t.view.devicePixelRatio = 1;
  addTearDown(t.view.reset);
  final boundary = GlobalKey();
  await t.pumpWidget(
    RepaintBoundary(
      key: boundary,
      child: MaterialApp(
        debugShowCheckedModeBanner: false,
        theme: buildAppTheme(
          brightness: dark ? Brightness.dark : Brightness.light,
        ),
        home: Scaffold(
          body: Column(children: [
            phone
                ? AndroidWorkspaceHeader(
                    side: 16,
                    columnWidth: 1280,
                    account: '홍길동',
                    server: 'vdi.example',
                    version: '1.0.10',
                    update: null,
                    hostUpdates: 0,
                    sessionAccess: activity,
                    onUpdates: () {},
                    onChangePassword: () {},
                    onSignOut: () {},
                  )
                : WorkspaceHeader(
                    side: 24,
                    columnWidth: 1400,
                    isDemo: false,
                    accountLabel: '홍길동',
                    server: 'vdi.example',
                    version: '1.0.10',
                    update: null,
                    sessionAccess: activity,
                    onUpdates: () {},
                    onClientInfo: () {},
                    onLog: () {},
                    onChangePassword: () {},
                    onSignOut: () {},
                  ),
          ]),
        ),
      ),
    ),
  );
  await t.pumpAndSettle();
  return boundary;
}

/// With MULTITAP_CAPTURE set to a folder, what the header looks like.
Future<void> _capture(WidgetTester t, GlobalKey boundary, String name) async {
  final folder = Platform.environment['MULTITAP_CAPTURE'];
  if (folder == null) return;
  await t.runAsync(() async {
    final image =
        await (boundary.currentContext!.findRenderObject()!
                as RenderRepaintBoundary)
            .toImage(pixelRatio: 2);
    final bytes = await image.toByteData(format: ui.ImageByteFormat.png);
    image.dispose();
    await Directory(folder).create(recursive: true);
    await File('$folder/$name.png').writeAsBytes(bytes!.buffer.asUint8List());
  });
}

void main() {
  setUpAll(() async {
    final font = FontLoader('Pretendard');
    for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
      font.addFont(rootBundle.load('assets/fonts/Pretendard-$weight.otf'));
    }
    await font.load();
    await (FontLoader(
      'MaterialIcons',
    )..addFont(rootBundle.load('fonts/MaterialIcons-Regular.otf'))).load();
  });

  for (final dark in [true, false]) {
    testWidgets('a usual window has it by name with its switch, dark=$dark', (
      t,
    ) async {
      final state = _Activity();
      addTearDown(state.dispose);
      final shot = await _show(
        t,
        state,
        size: const Size(1440, 90),
        dark: dark,
      );
      expect(find.text('자동 로그아웃 29:43'), findsOneWidget);
      expect(t.widget<Switch>(_key('session-idle-switch')).value, isTrue);
      await _capture(t, shot, 'wide-on-${dark ? 'dark' : 'light'}');
      final settings = t.getRect(_key('open-app-settings'));
      final control = t.getRect(_key('session-idle-switch'));
      await t.tap(_key('session-idle-switch'));
      await t.pumpAndSettle();
      expect(state.asked, [false]);
      expect(find.text('자동 로그아웃 꺼짐'), findsOneWidget);
      await _capture(t, shot, 'wide-off-${dark ? 'dark' : 'light'}');
      // The words get shorter; what was just pressed stays where it is.
      expect(t.getRect(_key('session-idle-switch')), control);
      expect(t.getRect(_key('open-app-settings')), settings);
      await t.tap(_key('session-idle-switch'));
      await t.pumpAndSettle();
      expect(state.asked, [false, true]);
      expect(t.takeException(), isNull);
    });
  }

  testWidgets('a screen reader hears the switch by its name', (t) async {
    final state = _Activity();
    addTearDown(state.dispose);
    final semantics = t.ensureSemantics();
    await _show(t, state, size: const Size(1440, 90));
    final node = t.getSemantics(_key('session-idle-switch'));
    expect(node.label, '자동 로그아웃');
    expect(node.flagsCollection.isToggled, ui.Tristate.isTrue);
    // Its own rectangle, not the header's.
    expect(node.rect.width, lessThan(80));
    semantics.dispose();
  });

  testWidgets('a phone reads its line as one switch', (t) async {
    final state = _Activity();
    addTearDown(state.dispose);
    final semantics = t.ensureSemantics();
    await _show(t, state, size: const Size(360, 200), phone: true);
    final node = t.getSemantics(_key('session-idle-button'));
    final data = node.getSemanticsData();
    // Whole minutes, not a time that changes every second.
    expect(data.label, contains('자동 로그아웃까지 30분'));
    expect(data.label, isNot(contains('29:43')));
    expect(data.flagsCollection.isToggled, ui.Tristate.isTrue);
    expect(data.hasAction(ui.SemanticsAction.tap), isTrue);
    expect(node.rect.size, const Size(328, 48));
    semantics.dispose();
  });

  for (final (name, size) in [
    ('tablet', const Size(800, 200)),
    ('small-tablet', const Size(600, 200)),
  ]) {
    testWidgets('a $name has it beside its buttons', (t) async {
      final state = _Activity();
      addTearDown(state.dispose);
      final shot = await _show(t, state, size: size, phone: true);
      expect(find.text('자동 로그아웃 29:43'), findsOneWidget);
      expect(find.text('Multitap'), findsOneWidget);
      expect(t.getSize(_key('workspace-header')).height, 56);
      await _capture(t, shot, name);
      final account = t.getRect(_key('account-menu'));
      await t.tap(_key('session-idle-button'));
      await t.pumpAndSettle();
      expect(state.asked, [false]);
      expect(find.text('자동 로그아웃 꺼짐'), findsOneWidget);
      expect(t.getRect(_key('account-menu')), account);
      expect(t.takeException(), isNull);
    });
  }

  testWidgets('waits for the server, and a refusal is told', (t) async {
    final state = _Activity()..response = Completer<void>();
    addTearDown(state.dispose);
    await _show(t, state, size: const Size(1440, 400));
    await t.tap(_key('session-idle-switch'));
    await t.pump();
    final control = t.widget<Switch>(_key('session-idle-switch'));
    expect(control.value, isTrue, reason: 'nothing is off before the answer');
    expect(control.onChanged, isNull);
    state.response!.completeError(StateError('synthetic'));
    await t.pump();
    await t.pump(const Duration(milliseconds: 300));
    expect(t.widget<Switch>(_key('session-idle-switch')).value, isTrue);
    expect(
      find.text('자동 로그아웃 설정을 변경하지 못했어요. 잠시 후 다시 시도하세요.'),
      findsOneWidget,
    );
    await t.pumpAndSettle(const Duration(seconds: 1));
  });

  for (final (phone, size) in [
    (false, const Size(800, 420)),
    (true, const Size(360, 420)),
  ]) {
    testWidgets('no room beside the buttons: a line of its own, phone=$phone', (
      t,
    ) async {
      final state = _Activity();
      addTearDown(state.dispose);
      final shot = await _show(t, state, size: size, phone: phone);
      // Name, time and switch at once: nothing has to be opened first.
      expect(find.text('자동 로그아웃 29:43'), findsOneWidget);
      expect(t.widget<Switch>(_key('session-idle-switch')).value, isTrue);
      final press = phone ? 'session-idle-button' : 'session-idle-switch';
      final before = t.getRect(_key(press));
      final toggle = t.getRect(_key('session-idle-switch'));
      if (phone) {
        // The whole line answers a finger, its switch at the far end.
        expect(before, const Rect.fromLTWH(16, 52, 328, 48));
        expect(toggle.right, closeTo(before.right, 2));
      }
      expect(
        before.top,
        greaterThanOrEqualTo(t.getRect(_key('open-app-settings')).bottom),
      );
      await _capture(t, shot, phone ? 'phone' : 'narrow');
      await t.tap(_key(press));
      await t.pumpAndSettle();
      expect(state.asked, [false]);
      expect(find.text('자동 로그아웃 꺼짐'), findsOneWidget);
      expect(t.widget<Switch>(_key('session-idle-switch')).value, isFalse);
      expect(t.getRect(_key('session-idle-switch')), toggle);
      await _capture(t, shot, phone ? 'phone-off' : 'narrow-off');
      await t.tap(_key(press));
      await t.pumpAndSettle();
      expect(state.asked, [false, true]);
      expect(t.takeException(), isNull);
    });
  }

  testWidgets('settings no longer hold a second switch', (t) async {
    final state = _Activity();
    addTearDown(state.dispose);
    await _show(t, state, size: const Size(1440, 800));
    await t.tap(_key('open-app-settings'));
    await t.pumpAndSettle();
    expect(_key('app-settings'), findsOneWidget);
    expect(
      find.descendant(
        of: _key('app-settings'),
        matching: find.byType(Switch),
      ),
      findsNothing,
    );
  });

  testWidgets('who may not change it sees the time alone', (t) async {
    final state = _Activity()..writable = false;
    addTearDown(state.dispose);
    await _show(t, state, size: const Size(1440, 90));
    expect(find.text('자동 로그아웃 29:43'), findsOneWidget);
    expect(find.byType(Switch), findsNothing);
    state.terminal = 'session_idle_timeout';
    state.changed();
    await t.pump();
    expect(_key('session-idle-badge'), findsNothing);
  });
}
