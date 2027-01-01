import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/host_settings_api.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/host_settings_screen.dart';

import 'host_settings_test.dart'
    show FakeCloseGuard, FakeHostSettings, isReadOnlyHostRequest;

// 자동으로 잠그지 않기 in Host settings (keep-unlocked-v1), beside 절전하지
// 않기. The helper is a recording fake; nothing here asks Windows anything.
class _Host extends FakeHostSettings {
  _Host({
    Object? enabled = false,
    String? state = 'off',
    super.administrator,
    bool has = true,
  }) : super(registered: true) {
    statusOverrides = {
      'keepAwake': {'enabled': administrator ? true : null},
      if (has)
        'keepUnlocked': {'enabled': enabled, if (state != null) 'state': state},
    };
  }

  /// The helper's answer to setKeepUnlocked; null answers what was asked.
  Map<String, dynamic>? answer;
  bool refuse = false;

  @override
  Future<Map<String, dynamic>> request(
    String action, [
    Map<String, dynamic> fields = const {},
  ]) async {
    if (action != 'setKeepUnlocked') return super.request(action, fields);
    requests.add({'action': action, ...fields});
    if (refuse) {
      throw HostSettingsException(
        hostTransportFailure('host_keep_unlocked_save_failed'),
      );
    }
    final on = fields['enabled'] == true;
    final reply =
        answer ?? {'enabled': on, 'serviceTold': true, 'state': on ? 'on' : 'off'};
    statusOverrides = {
      ...statusOverrides,
      'keepUnlocked': {'enabled': reply['enabled'], 'state': reply['state']},
    };
    return {'ok': true, 'keepUnlocked': reply};
  }
}

void main() {
  Future<void> open(
    WidgetTester t,
    FakeHostSettings api, {
    // As Host settings opens (windows/runner/main.cpp).
    Size size = const Size(696, 800),
  }) async {
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = size;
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

  const panel = Key('host-keep-unlocked'),
      state = Key('host-keep-unlocked-state'),
      note = Key('host-keep-unlocked-note'),
      toggle = Key('host-keep-unlocked-toggle');
  // The state, and under it what is not as the switch says.
  String shown(WidgetTester t) => [
    t.widget<SelectableText>(find.byKey(state)).data!,
    for (final element in find.byKey(note).evaluate())
      (element.widget as Text).data,
  ].join('\n');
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
  Future<void> press(WidgetTester t) async {
    await t.tap(find.byKey(toggle));
    await t.pumpAndSettle();
  }

  List<Map<String, dynamic>> sets(FakeHostSettings api) =>
      api.requests.where((r) => r['action'] == 'setKeepUnlocked').toList();

  testWidgets('It stands under Keep awake, off, and changes both ways', (
    t,
  ) async {
    final api = _Host();
    await open(t, api);
    expect(find.text('자동으로 잠그지 않기'), findsOneWidget);
    // What it costs is said before it is turned on.
    expect(find.textContaining('PC 앞에 있는 사람은 누구나'), findsOneWidget);
    expect([shown(t), label(t)], ['꺼짐', '켜기']);
    final awake = t.getRect(find.byKey(const Key('host-keep-awake')));
    final here = t.getRect(find.byKey(panel));
    expect(here.top, greaterThanOrEqualTo(awake.bottom));
    expect(here.left, awake.left);
    // In sight without looking for it.
    expect(t.getRect(find.byKey(panel)).bottom, lessThanOrEqualTo(800));
    expect(api.requests.every(isReadOnlyHostRequest), isTrue);

    await press(t);
    expect(sets(api), [
      {'action': 'setKeepUnlocked', 'enabled': true},
    ]);
    expect([shown(t), label(t)], ['켜짐', '끄기']);
    expect(find.byKey(const Key('host-confirm-dialog')), findsNothing);
    expect(find.byKey(const Key('host-result-dialog')), findsNothing);
    expect(find.textContaining('Windows가 스스로 잠기지 않아요'), findsOneWidget);

    await press(t);
    expect(sets(api).last, {'action': 'setKeepUnlocked', 'enabled': false});
    expect(shown(t), '꺼짐');
    expect(find.textContaining('Windows 설정대로 잠겨요'), findsOneWidget);
    // The other switch is another switch.
    expect(
      api.requests.where((r) => r['action'] == 'setKeepAwake'),
      isEmpty,
    );
  });

  testWidgets('On, and a policy of the PC still locks it: the row says so', (
    t,
  ) async {
    final api = _Host(enabled: true, state: 'policy');
    await open(t, api);
    expect(shown(t), '켜짐\nPC에 잠그는 정책이 있어, 켜 두어도 잠길 수 있어요.');
    expect(pressable(t), isTrue);
    await t.pumpWidget(const SizedBox.shrink());

    // Turned on with such a policy there: told at once, and no failure.
    final now = _Host()
      ..answer = {'enabled': true, 'serviceTold': true, 'state': 'policy'};
    await open(t, now);
    await press(t);
    expect(find.byKey(const Key('host-result-dialog')), findsNothing);
    expect(find.textContaining('잠그는 정책이 있어'), findsWidgets);
    expect(shown(t), startsWith('켜짐\n'));
  });

  testWidgets('What Windows refused, what waits and what stayed are said', (
    t,
  ) async {
    for (final (on, word, text) in [
      (true, 'refused', '켜짐\nWindows가 일부 설정을 받아들이지 않아 잠길 수 있어요.'),
      (true, 'waiting', '켜짐\nHost 서비스가 켜져 있고 Windows에 로그인하면 적용돼요.'),
      (false, 'left', '꺼짐\nWindows 설정 일부를 되돌리지 못했어요.'),
      (true, 'on', '켜짐'),
      // A word of a later helper is not guessed at.
      (true, 'later', '켜짐'),
    ]) {
      await open(t, _Host(enabled: on, state: word));
      expect(shown(t), text, reason: word);
      await t.pumpWidget(const SizedBox.shrink());
    }
  });

  testWidgets('A choice that was not written is a failure, and the row stays', (
    t,
  ) async {
    final api = _Host(enabled: true, state: 'on')..refuse = true;
    await open(t, api);
    await press(t);
    expect(find.byKey(const Key('host-result-dialog')), findsOneWidget);
    expect(
      find.textContaining('자동으로 잠그지 않기를 저장하지 못했어요'),
      findsWidgets,
    );
    expect(find.textContaining('host_keep_unlocked'), findsNothing);
    expect([shown(t), label(t)], ['켜짐', '끄기']);
  });

  testWidgets('Without administrator rights nothing is told or changed', (
    t,
  ) async {
    final api = _Host(enabled: null, state: null, administrator: false);
    await open(t, api);
    expect(shown(t), '—');
    expect(pressable(t), isFalse);
    expect(sets(api), isEmpty);
  });

  testWidgets('A helper from before the switch shows no panel', (t) async {
    await open(t, _Host(has: false));
    expect(find.byKey(const Key('host-keep-awake')), findsOneWidget);
    expect(find.byKey(panel), findsNothing);
  });

  testWidgets('A small window holds both, nothing cut off', (t) async {
    await open(
      t,
      _Host(enabled: true, state: 'policy'),
      size: const Size(600, 520),
    );
    await t.ensureVisible(find.byKey(toggle));
    await t.pumpAndSettle();
    expect(t.takeException(), isNull);
    expect(t.getRect(find.byKey(panel)).right, lessThanOrEqualTo(600));
  });

  test('What the helper answered, as the page says it', () {
    ({bool ok, String message}) read(Object? answer, bool wanted) =>
        hostKeepUnlockedResult({'keepUnlocked': answer}, wanted);
    Map<String, dynamic> reply(bool on, String state, {bool told = true}) => {
      'enabled': on,
      'serviceTold': told,
      'state': state,
    };
    for (final (answer, wanted, ok, message) in [
      (reply(true, 'on'), true, true, '자동으로 잠그지 않기를 켰어요. Windows가 스스로 잠기지 않아요.'),
      (reply(false, 'off'), false, true, '자동으로 잠그지 않기를 껐어요. Windows 설정대로 잠겨요.'),
      (reply(true, 'waiting', told: false), true, true, '저장했어요. Host 서비스가 다시 시작되면 적용돼요.'),
      (reply(true, 'waiting'), true, true, 'Host 서비스가 켜져 있고 Windows에 로그인하면 적용돼요.'),
      (reply(true, 'policy'), true, true, 'PC에 잠그는 정책이 있어, 켜 두어도 잠길 수 있어요.'),
      (reply(true, 'refused'), true, false, 'Windows가 일부 설정을 받아들이지 않아 잠길 수 있어요.'),
      (reply(false, 'left'), false, false, 'Windows 설정 일부를 되돌리지 못했어요.'),
      (reply(false, 'off'), true, false, '자동으로 잠그지 않기를 저장하지 못했어요. 다시 해 보세요.'),
      ('on', true, false, '자동으로 잠그지 않기를 저장하지 못했어요. 다시 해 보세요.'),
      (null, true, false, '자동으로 잠그지 않기를 저장하지 못했어요. 다시 해 보세요.'),
    ]) {
      final result = read(answer, wanted);
      expect([result.ok, result.message], [ok, message], reason: '$answer');
    }
  });
}
