// What a power action that failed leaves at its desktop: the card's second
// line and the reason in 자세히, from the task the broker keeps. Models and the
// shared card only; the way through the app is in power_flow_test.dart.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/l10n/app_localizations.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/vm_resources.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_menu.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/desktop_tile.dart';

import 'power_api_test.dart' show taskId;

const _stillOn = 'VM quit/powerdown failed - got timeout';
final _ended = DateTime.utc(2026, 12, 27, 3);

DesktopMachine _desktop({
  bool pc = false,
  bool on = true,
  bool stale = false,
  bool busy = false,
  String action = 'shutdown',
  String status = 'stopped',
  String? exit = _stillOn,
  DateTime? usedAt,

  /// How long it has run at [sampled], as Proxmox or the PC's Host reports it.
  Duration? uptime,
  DateTime? sampled,
  DesktopUse use = DesktopUse.idle,
  String? useAccount,
}) => machineFromBroker(
  BrokerDesktop(
    id: 'qa',
    name: 'QA',
    kind: pc ? 'pc' : 'vm',
    description: '',
    os: 'Windows',
    status: on ? 'ready' : 'host_offline',
    canConnect: on,
    localPcApproved: pc,
    hostConnected: on,
    display: const VirtualDisplayState(
      supported: true,
      activeCount: 1,
      stale: false,
    ),
    monitors: const [
      RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
    ],
    power: BrokerPowerSnapshot(
      state: on
          ? 'running'
          : pc
          ? 'unknown'
          : 'stopped',
      stale: stale,
      checkedAt: _ended,
    ),
    powerBusy: busy,
    powerTask: BrokerPowerTask(
      id: taskId,
      desktopId: 'qa',
      action: action,
      status: status,
      exitStatus: exit,
      checkedAt: _ended,
    ),
    resources: VmResources(
      uptimeSeconds: uptime?.inSeconds,
      checkedAt: sampled ?? _ended,
      stale: false,
    ),
    organize: DesktopOrganize(supported: true, lastUsedAt: usedAt),
    use: use,
    useAccount: useAccount,
  ),
);

/// The card's second line, and the 전원 row of 자세히.
(String, ReadinessCheck) _says(DesktopMachine machine) {
  final readiness = DesktopReadiness.of(machine);
  return (readiness.detail, readiness.checks.first);
}

const _on = '서버가 연결할 수 있다고 알려 줬어요.';
const _off = '‘켜기’를 누르면 데스크톱이 켜져요.';

void main() {
  test('Each action that failed is named, with its reason as a warning', () {
    for (final (on, action, exit, line, reason) in [
      (
        false,
        'start',
        'graphics_card_refused',
        '켜지 못했어요',
        '그래픽카드를 나눠 받지 못해 켜지 못했어요.\n'
            '그래픽카드를 쓰는 다른 데스크톱을 끄고 다시 켜거나, 관리자에게 알려 주세요.',
      ),
      (
        true,
        'shutdown',
        _stillOn,
        '종료하지 못했어요',
        'Windows가 꺼지지 않아서 아직 켜져 있어요.\n멈춘 것 같으면 전원 메뉴에서 정지를 누르세요.',
      ),
      (
        true,
        'reboot',
        _stillOn,
        '다시 시작하지 못했어요',
        'Windows가 꺼지지 않아서 아직 켜져 있어요.\n멈춘 것 같으면 전원 메뉴에서 정지를 누르세요.',
      ),
      (
        true,
        'stop',
        "can't lock file 'lock-1.conf' - got timeout",
        '정지하지 못했어요',
        '정지하지 못했어요\n계속되면 관리자에게 알려 주세요.\n'
            "Proxmox: can't lock file 'lock-1.conf' - got timeout",
      ),
      // It went off and did not come back.
      (
        false,
        'reboot',
        'start failed: QEMU exited with code 1',
        '다시 시작하지 못했어요',
        '다시 시작하지 못했어요\n계속되면 관리자에게 알려 주세요.\n'
            'Proxmox: start failed: QEMU exited with code 1',
      ),
      // The server's own word is not a sentence of Proxmox.
      (
        false,
        'start',
        'request_rejected',
        '켜지 못했어요',
        '켜지 못했어요\n계속되면 관리자에게 알려 주세요.',
      ),
    ]) {
      final (detail, power) = _says(
        _desktop(on: on, action: action, exit: exit),
      );
      expect(detail, line, reason: '$action $exit');
      expect(power.detail, reason, reason: '$action $exit');
      expect(power.state, CheckState.warn, reason: '$action $exit');
      // 켜기 stays beside the reason of a desktop that is off.
      expect(power.action, on ? null : ReadinessAction.start);
    }
  });

  test('Nothing is said while nothing failed, or what it left is over', () {
    for (final (what, machine, line) in [
      ('worked', _desktop(exit: 'OK'), _on),
      ('worked', _desktop(on: false, action: 'start', exit: 'OK'), _off),
      ('a stop followed it', _desktop(status: 'superseded', exit: null), _on),
      ('no result', _desktop(status: 'unknown', exit: null), _on),
      // Somebody turned it on, or Windows went down late after all.
      ('on by now', _desktop(action: 'start', exit: 'VM is locked'), _on),
      ('off by now', _desktop(on: false), _off),
      ('off by now', _desktop(on: false, action: 'reboot'), _off),
      (
        'used since',
        _desktop(usedAt: _ended.add(const Duration(minutes: 1))),
        _on,
      ),
      (
        'used since, and off again',
        _desktop(
          on: false,
          action: 'start',
          exit: 'VM is locked',
          usedAt: _ended.add(const Duration(minutes: 1)),
        ),
        _off,
      ),
      (
        'started since',
        _desktop(
          uptime: const Duration(minutes: 9),
          sampled: _ended.add(const Duration(minutes: 10)),
        ),
        _on,
      ),
    ]) {
      final (detail, power) = _says(machine);
      expect(detail, line, reason: what);
      expect(power.state, line == _on ? CheckState.ok : CheckState.warn);
      expect(power.detail, line == _on ? '켜짐' : '꺼져 있어요', reason: what);
    }
    // Another one is on its way.
    final busy = DesktopReadiness.of(_desktop(busy: true));
    expect(busy.phase, TilePhase.power);
    expect(busy.checks.first.state, CheckState.unknown);
  });

  test('What happened before it changes nothing', () {
    final (detail, _) = _says(
      _desktop(
        usedAt: _ended.subtract(const Duration(minutes: 5)),
        uptime: const Duration(hours: 9),
        sampled: _ended.add(const Duration(hours: 1)),
      ),
    );
    expect(detail, '종료하지 못했어요');
  });

  test('A state Proxmox does not tell now is not called a failure', () {
    // Its Host answers, so it is ready; whether it is still the same is open.
    final (detail, power) = _says(_desktop(stale: true));
    expect(detail, _on);
    expect(power.state, CheckState.ok);
  });

  test('A local PC tells why it did not shut down or restart', () {
    for (final (action, exit, line, reason) in [
      (
        'shutdown',
        'other_users_signed_in',
        '종료하지 못했어요',
        const BrokerException('other_users_signed_in').message,
      ),
      (
        'reboot',
        'machine_locked',
        '다시 시작하지 못했어요',
        const BrokerException('machine_locked').message,
      ),
    ]) {
      final (detail, power) = _says(
        _desktop(pc: true, action: action, exit: exit),
      );
      expect(detail, line);
      expect(power.detail, reason);
      expect(power.state, CheckState.warn);
    }
    // One that did not wake has its own window, which stays until it is
    // closed; whether it was on since then is nothing this list says.
    final asleep = DesktopReadiness.of(
      _desktop(pc: true, on: false, action: 'start', exit: 'wake_timeout'),
    );
    expect(asleep.checks.first.state, isNot(CheckState.warn));
  });

  test('A local PC that is still on says what may hold it, in both languages', () {
    addTearDown(() => AppLanguageController.debugSystemLanguage = 'ko');
    for (final (language, shutdown, restart, notice, more) in [
      (
        'ko',
        '종료하지 못했어요',
        '다시 시작하지 못했어요',
        '요청을 받고도 로컬 PC가 꺼지지 않았어요.\n'
            '본체 화면에 저장을 묻는 창이 있나 보세요.',
        '반응이 없으면 본체 전원을 길게 누르세요.',
      ),
      (
        'en',
        "Couldn't shut down",
        "Couldn't restart",
        'The local PC accepted, but is still on.\n'
            'Check its screen for a save prompt.',
        "If it's frozen, hold its power button.",
      ),
    ]) {
      AppLanguageController.debugSystemLanguage = language;
      // Two lines are what a notice on a phone has room for.
      expect(const BrokerException('windows_still_on').message, notice);
      for (final (action, line) in [
        ('shutdown', shutdown),
        ('reboot', restart),
      ]) {
        final (detail, power) = _says(
          _desktop(pc: true, action: action, exit: 'windows_still_on'),
        );
        expect(detail, line);
        expect(power.detail, '$notice\n$more');
        expect(power.state, CheckState.warn);
      }
    }
  });

  test('A local PC that ended after all, or was used since, says nothing', () {
    for (final (what, machine) in [
      ('off', _desktop(pc: true, on: false, exit: 'windows_still_on')),
      (
        'used since',
        _desktop(
          pc: true,
          exit: 'windows_still_on',
          usedAt: _ended.add(const Duration(minutes: 1)),
        ),
      ),
      (
        'started since',
        _desktop(
          pc: true,
          action: 'reboot',
          exit: 'windows_still_on',
          uptime: const Duration(minutes: 9),
          sampled: _ended.add(const Duration(minutes: 10)),
        ),
      ),
    ]) {
      expect(DesktopReadiness.of(machine).powerFailure, isNull, reason: what);
    }
  });

  test('A list that is merged keeps it', () {
    for (final copy in <DesktopMachine Function(DesktopMachine)>[
      (m) => m.withDisplay(m.display),
      (m) => m.withResources(m.resources),
      (m) => m.withOrganize(m.organize),
      (m) => m.withPcPower(m.pcPower),
      (m) => m.withHostUpdate(HostUpdateState.absent),
    ]) {
      final used = _ended.add(const Duration(minutes: 1));
      expect(_says(copy(_desktop())).$1, '종료하지 못했어요');
      // With the time it ended: what came later still ends it.
      expect(
        _says(copy(_desktop()).withOrganize(
          DesktopOrganize(supported: true, lastUsedAt: used),
        )).$1,
        _on,
      );
    }
  });

  group('The card', () {
    Future<void> card(
      WidgetTester tester,
      DesktopMachine machine, {
      bool touch = false,
      VoidCallback? details,
    }) => tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: Scaffold(
          body: Center(
            child: SizedBox(
              width: 360,
              height: 530,
              child: DesktopTile(
                machine: machine,
                readiness: DesktopReadiness.of(machine),
                actions: DesktopActions(details: details ?? () {}),
                // The phone's cards have no window mode to name.
                mode: touch ? null : SessionDisplayMode.windowed,
                pictureHeight: 200,
                touch: touch,
              ),
            ),
          ),
        ),
      ),
    );
    String line(WidgetTester tester) =>
        tester.widget<Text>(find.byKey(const Key('status-detail-qa'))).data!;
    final link = find.byKey(const Key('stream-state-qa'));

    testWidgets('names the failure in its second line, with 자세히 beside it', (
      tester,
    ) async {
      var details = 0;
      for (final touch in [false, true]) {
        await card(tester, _desktop(exit: 'OK'), touch: touch);
        expect(link, findsNothing);
        await card(
          tester,
          _desktop(),
          touch: touch,
          details: () => details++,
        );
        expect(line(tester), '종료하지 못했어요');
        await tester.tap(link);
      }
      expect(details, 2);
    });

    testWidgets('says first who uses the desktop now', (tester) async {
      await card(
        tester,
        _desktop(use: DesktopUse.other, useAccount: 'qa-user'),
      );
      expect(line(tester), contains('qa-user'));
      expect(link, findsOneWidget);
    });
  });

  testWidgets('The rows of the list name it as well', (tester) async {
    Future<void> row(DesktopMachine machine, {bool dense = false}) =>
        tester.pumpWidget(
          MaterialApp(
            theme: buildAppTheme(),
            home: Scaffold(
              body: DesktopRow(
                machine: machine,
                readiness: DesktopReadiness.of(machine),
                actions: DesktopActions(details: () {}),
                mode: SessionDisplayMode.windowed,
                dense: dense,
              ),
            ),
          ),
        );
    final status = find.byKey(const Key('status-qa'));
    final link = find.byKey(const Key('stream-state-qa'));
    for (final on in [true, false]) {
      await row(_desktop(on: on, action: 'start', exit: 'OK'));
      expect(link, findsNothing);
      final failed = _desktop(
        on: on,
        action: on ? 'shutdown' : 'start',
        exit: _stillOn,
      );
      final words = on ? '종료하지 못했어요' : '켜지 못했어요';
      await row(failed);
      expect(tester.widget<Text>(status).data, endsWith(words));
      expect(link, findsOneWidget);
      await row(failed, dense: true);
      expect(link, findsOneWidget);
    }
  });

  test('a start refused because the same Windows runs elsewhere says so', () {
    expect(
      const BrokerException('desktop_runs_elsewhere', 409).message,
      '이 데스크톱은 지금 다른 곳에서 켜져 있어요.\n관리자에게 알려 주세요.',
    );
    expect(
      lookupAppLocalizations(const Locale('en')).desktopRunsElsewhere,
      'This desktop is running somewhere else right now.\nTell your administrator.',
    );
  });
}
