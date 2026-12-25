import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/host_settings_api.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/host_settings_screen.dart';

import 'host_settings_test.dart'
    show FakeCloseGuard, FakeHostSettings, isReadOnlyHostRequest;

// 절전하지 않기 in Host settings (host-awake-v1): the choice the service
// keeps is shown and changed at the PC itself. The helper is a recording
// fake; nothing here asks Windows anything.
class _Host extends FakeHostSettings {
  _Host({Object? enabled = false, super.administrator, bool has = true})
    : super(registered: true) {
    if (has) statusOverrides = {'keepAwake': {'enabled': enabled}};
  }

  /// The helper's answer to setKeepAwake; null answers what was asked.
  Map<String, dynamic>? answer;
  bool refuse = false;

  @override
  Future<Map<String, dynamic>> request(
    String action, [
    Map<String, dynamic> fields = const {},
  ]) async {
    if (action != 'setKeepAwake') return super.request(action, fields);
    requests.add({'action': action, ...fields});
    // The helper's error as the real transport hands it on (NativeHostSettingsApi).
    if (refuse) {
      throw HostSettingsException(
        hostTransportFailure('host_awake_save_failed'),
      );
    }
    final reply =
        answer ?? {'enabled': fields['enabled'], 'serviceTold': true};
    // The next status says what the file holds, as the real helper's does.
    statusOverrides = {'keepAwake': {'enabled': reply['enabled']}};
    return {'ok': true, 'keepAwake': reply};
  }
}

void main() {
  Future<void> open(WidgetTester t, FakeHostSettings api) async {
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = const Size(1100, 900);
    addTearDown(t.view.resetPhysicalSize);
    addTearDown(t.view.resetDevicePixelRatio);
    await t.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(brightness: Brightness.dark),
        home: HostSettingsScreen(api: api, closeGuard: FakeCloseGuard()),
      ),
    );
    await t.pumpAndSettle();
    await t.tap(find.byKey(const Key('host-nav-1')));
    await t.pumpAndSettle();
  }

  const panel = Key('host-keep-awake'),
      state = Key('host-keep-awake-state'),
      toggle = Key('host-keep-awake-toggle');
  // The row's value is a text that can be selected; the button's words are
  // the app's own text widget.
  String shown(WidgetTester t) => t
      .widget<SelectableText>(
        find.descendant(
          of: find.byKey(state),
          matching: find.byType(SelectableText),
        ),
      )
      .data!;
  String label(WidgetTester t) => t
      .widget<Text>(
        find.descendant(
          of: find.byKey(toggle),
          matching: find.byWidgetPredicate((widget) => widget is Text),
        ),
      )
      .data!;
  bool pressable(WidgetTester t) =>
      t.widget<OutlinedButton>(find.byKey(toggle)).onPressed != null;
  List<Map<String, dynamic>> sets(FakeHostSettings api) =>
      api.requests.where((r) => r['action'] == 'setKeepAwake').toList();

  testWidgets('The server page shows the choice and changes it both ways', (
    t,
  ) async {
    final api = _Host();
    await open(t, api);
    expect(find.byKey(panel), findsOneWidget);
    expect(find.text('절전하지 않기'), findsOneWidget);
    expect(shown(t), '꺼짐');
    expect(label(t), '켜기');
    expect(api.requests.every(isReadOnlyHostRequest), isTrue);

    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(sets(api), [
      {'action': 'setKeepAwake', 'enabled': true},
    ]);
    expect(shown(t), '켜짐');
    expect(label(t), '끄기');
    // The row says it: no confirmation and no result window.
    expect(find.byKey(const Key('host-confirm-dialog')), findsNothing);
    expect(find.byKey(const Key('host-result-dialog')), findsNothing);
    expect(find.textContaining('절전하지 않기를 켰어요'), findsOneWidget);

    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(sets(api).last, {'action': 'setKeepAwake', 'enabled': false});
    expect(shown(t), '꺼짐');
    expect(find.textContaining('절전하지 않기를 껐어요'), findsOneWidget);
  });

  testWidgets('A choice the service could not be told of says when it applies', (
    t,
  ) async {
    final api = _Host()..answer = {'enabled': true, 'serviceTold': false};
    await open(t, api);
    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(
      find.textContaining('Host 서비스가 다시 시작되면 적용돼요'),
      findsOneWidget,
    );
    expect(shown(t), '켜짐');
  });

  testWidgets('A choice that was not written is a failure, and the row stays', (
    t,
  ) async {
    final wrong = _Host()..answer = {'enabled': false, 'serviceTold': true};
    await open(t, wrong);
    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(find.textContaining('절전하지 않기를 저장하지 못했어요'), findsWidgets);
    expect(shown(t), '꺼짐');
    // The failure has its window; closing it leaves the page as it was.
    await t.tap(find.byKey(const Key('host-result-close')));
    await t.pumpAndSettle();
    await t.pumpWidget(const SizedBox.shrink());

    final refused = _Host(enabled: true)..refuse = true;
    await open(t, refused);
    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(find.byKey(const Key('host-result-dialog')), findsOneWidget);
    // In words, not as the helper's code.
    expect(find.textContaining('절전하지 않기를 저장하지 못했어요'), findsWidgets);
    expect(find.textContaining('host_awake_save_failed'), findsNothing);
    expect(shown(t), '켜짐');
    expect(label(t), '끄기');
  });

  testWidgets('Without administrator rights the choice is not told and cannot be changed', (
    t,
  ) async {
    final api = _Host(enabled: null, administrator: false);
    await open(t, api);
    expect(find.byKey(panel), findsOneWidget);
    expect(shown(t), '—');
    expect(pressable(t), isFalse);
    expect(sets(api), isEmpty);
  });

  testWidgets('A helper from before the switch shows no panel', (t) async {
    final api = _Host(has: false);
    await open(t, api);
    expect(find.byKey(const Key('host-change-server')), findsOneWidget);
    expect(find.byKey(panel), findsNothing);
  });

  test('What the helper answered, as the page says it', () {
    final on = hostKeepAwakeResult({
      'keepAwake': {'enabled': true, 'serviceTold': true},
    }, true);
    expect([on.ok, on.message], [
      true,
      '절전하지 않기를 켰어요. PC가 스스로 절전에 들어가지 않아요.',
    ]);
    final off = hostKeepAwakeResult({
      'keepAwake': {'enabled': false, 'serviceTold': true},
    }, false);
    expect([off.ok, off.message], [
      true,
      '절전하지 않기를 껐어요. Windows 설정대로 절전해요.',
    ]);
    final later = hostKeepAwakeResult({
      'keepAwake': {'enabled': true, 'serviceTold': false},
    }, true);
    expect([later.ok, later.message], [
      true,
      '저장했어요. Host 서비스가 다시 시작되면 적용돼요.',
    ]);
    for (final wrong in <Map<String, dynamic>>[
      {},
      {'keepAwake': 'on'},
      {
        'keepAwake': {'enabled': false, 'serviceTold': true},
      },
      {
        'keepAwake': {'enabled': 'true', 'serviceTold': true},
      },
    ]) {
      final result = hostKeepAwakeResult(wrong, true);
      expect([result.ok, result.message], [
        false,
        '절전하지 않기를 저장하지 못했어요. 다시 해 보세요.',
      ], reason: '$wrong');
    }
  });
}
