// Isolated AOT target. Never selected by the product build. It uses real
// Flutter engines/HWNDs, production views and native close guards; broker/media
// are intentionally unavailable fixtures. No credentials, network or VM calls.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:multitap_client/data/appearance_settings.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/product_log.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/window_close_guard.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/session_window.dart';
import 'package:multitap_client/ui/themed_app.dart';

class QaApi implements BrokerApi {
  @override
  Future<List<BrokerDesktop>> desktops(String token) async => [
    const BrokerDesktop(
      id: 'pve-149',
      name: 'Isolated stream',
      kind: 'vm',
      description: '',
      os: 'Windows',
      status: 'ready',
      canConnect: true,
    ),
    const BrokerDesktop(
      id: 'pve-150',
      name: 'Isolated stream 2',
      kind: 'vm',
      description: '',
      os: 'Windows',
      status: 'ready',
      canConnect: true,
    ),
  ];
  @override
  Future<BrokerConnection> connect(
    String token,
    String desktopId, {
    String mode = 'stream',
    StreamOptions? options,
  }) async {
    throw const BrokerException('network_error');
  }

  @override
  void close() {}
  @override
  dynamic noSuchMethod(Invocation invocation) =>
      throw StateError('Unexpected broker call');
}

class QaChild extends StatelessWidget {
  const QaChild({super.key, required this.launch});
  final SessionWindowLaunch launch;
  @override
  Widget build(BuildContext context) =>
      SessionWindow(launch: launch, api: QaApi());
}

/// --qa-stress=<seconds>: windows that draw all the time, while others open and
/// close. The engines of one process share one Direct3D device, so this is where
/// a fault between two of them shows. As long again for windows that are closed at once.
class QaStress extends StatefulWidget {
  const QaStress({super.key});
  @override
  State<QaStress> createState() => _QaStressState();
}

class _QaStressState extends State<QaStress>
    with SingleTickerProviderStateMixin {
  late final _turn = AnimationController(
    vsync: this,
    duration: const Duration(seconds: 1),
  )..repeat();
  @override
  void initState() {
    super.initState();
    unawaited(SessionWindows.channel.invokeMethod<void>('ready'));
    final guard = WindowCloseGuard.windows();
    guard.attach(() async => guard.close());
    unawaited(guard.update(busy: false, dirty: false));
    SessionWindows.bindRetirement(() async => guard.close());
  }

  @override
  void dispose() {
    _turn.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: _turn,
    builder: (context, _) => Stack(
      children: [
        const Positioned.fill(child: ColoredBox(color: Color(0xFF080D16))),
        for (var i = 0; i < 24; i++)
          Positioned(
            left: 40.0 * (i % 8),
            top: 120.0 * (i ~/ 8) + 60 * _turn.value,
            child: Opacity(
              opacity: 0.4 + 0.5 * _turn.value,
              child: Transform.rotate(
                angle: _turn.value * 6.28 + i,
                child: Card(
                  elevation: 8,
                  child: Padding(
                    padding: const EdgeInsets.all(12),
                    child: Text('창 $i ${(_turn.value * 1000).round()}'),
                  ),
                ),
              ),
            ),
          ),
        const Center(child: CircularProgressIndicator()),
      ],
    ),
  );
}

/// --qa-cycles=<count>: one window after another opens and closes, and what the
/// process holds afterwards (private memory, MB) must not grow with each.
Future<Map<String, Object?>> cycles(int count) async {
  final commit = <Object?>[];
  for (var i = 0; i < count; i++) {
    check(await openNamed(149) == true, 'cycle_open');
    await until('cycle', (state) => state['childFirstFrames'] == 1);
    await Future<void>.delayed(const Duration(milliseconds: 300));
    await SessionWindows.closeAll('logout');
    await waitCount(0);
    await Future<void>.delayed(const Duration(milliseconds: 500));
    commit.add((await snapshot())['commitMb']);
  }
  await Future<void>.delayed(const Duration(seconds: 10));
  return {'cycles': count, 'commitMb': commit, 'after10s': (await snapshot())['commitMb']};
}

Future<Map<String, Object?>> stress(int seconds) async {
  final watch = Stopwatch()..start();
  var opened = 0, frames = 0;
  WidgetsBinding.instance.addTimingsCallback((drawn) => frames += drawn.length);
  for (final id in [501, 502, 503]) {
    check(await openNamed(id) == true, 'stress_open');
    opened++;
  }
  await until('stress_steady', (state) => state['childFirstFrames'] == 3);
  for (var id = 510; watch.elapsed.inSeconds < seconds; id++) {
    check(await openNamed(id) == true, 'stress_cycle_open');
    opened++;
    await until('stress_cycle', (state) => state['childFirstFrames'] == 4);
    await Future<void>.delayed(Duration(milliseconds: 37 * (id % 7)));
    await SessionWindows.channel.invokeMethod<void>('qaRequestClose', {
      'key': '$_fixture|pve-$id',
    });
    await until('stress_cycle_closed', (state) => state['childWindows'] == 3);
  }
  // A window closed again while it draws its first picture.
  var closedAtOnce = 0;
  for (var id = 550; watch.elapsed.inSeconds < seconds * 2; id++) {
    await prepare(id);
    if (id.isEven) {
      await until(
        'stress_spare_$closedAtOnce',
        (state) => state['spareWaiting'] == true,
      );
    }
    check(await openNamed(id) == true, 'stress_spare_open');
    await Future<void>.delayed(Duration(milliseconds: 7 * (id % 17)));
    if (id % 10 == 9) {
      await SessionWindows.closeAll('logout');
      await waitCount(0);
    } else {
      await SessionWindows.channel.invokeMethod<void>('qaRequestClose', {
        'key': '$_fixture|pve-$id',
      });
      await until('stress_closed_at_once', (state) {
        final left = state['childWindows'];
        return left == 3 || left == 0;
      });
    }
    closedAtOnce++;
  }
  return {
    'seconds': watch.elapsed.inSeconds,
    'windows': opened,
    'closedAtOnce': closedAtOnce,
    'launcherFrames': frames,
  };
}

void check(bool value, String reason) {
  if (!value) throw StateError(reason);
}

Future<Map<Object?, Object?>> snapshot() async => (await SessionWindows.channel
    .invokeMapMethod<Object?, Object?>('qaSnapshot'))!;
Future<Map<Object?, Object?>> waitCount(int count) async {
  for (var i = 0; i < 160; i++) {
    final value = await snapshot();
    if (value['childWindows'] == count &&
        value['engineCount'] == count + 1 &&
        value['opening'] == false) {
      return value;
    }
    await Future<void>.delayed(const Duration(milliseconds: 100));
  }
  throw StateError('window_count_timeout_$count');
}

Future<Map<Object?, Object?>> open(int id) async {
  final launch = SessionWindowLaunch(
    origin: Uri.parse('https://fixture.invalid'),
    token: 'isolated-memory-only',
    expiresAt: DateTime.now().add(const Duration(minutes: 3)),
    desktopId: 'pve-$id',
    name: 'Isolated stream $id',
    mode: SessionDisplayMode.windowed,
    options: const StreamOptions(),
  );
  return (await SessionWindows.channel.invokeMapMethod<Object?, Object?>(
    'open',
    {
      'key': 'qa-$id',
      'title': 'Multitap isolated session QA',
      'payload': launch.toMap(),
    },
  ))!;
}

const _fixture = 'https://fixture.invalid';

Future<void> prepare(int id) => SessionWindows.prepare(
  origin: Uri.parse(_fixture),
  desktopId: 'pve-$id',
  name: 'Isolated stream $id',
);

Future<bool?> openNamed(int id) async => (await SessionWindows.open(
  SessionWindowLaunch(
    origin: Uri.parse(_fixture),
    token: 'isolated-memory-only',
    expiresAt: DateTime.now().add(const Duration(minutes: 3)),
    desktopId: 'pve-$id',
    name: 'Isolated stream $id',
    mode: SessionDisplayMode.windowed,
    options: const StreamOptions(),
  ),
))?.opened;

Future<Map<Object?, Object?>> until(
  String what,
  bool Function(Map<Object?, Object?> state) ready,
) async {
  final watch = Stopwatch()..start();
  var state = const <Object?, Object?>{};
  while (watch.elapsedMilliseconds < 15000) {
    state = await snapshot();
    if (ready(state)) return state;
    await Future<void>.delayed(const Duration(milliseconds: 5));
  }
  throw StateError('timeout_$what $state');
}

/// spare-window-v1: a window made ahead, its use and every way it goes away.
Future<Map<String, Object?>> spareWindow() async {
  bool gone(Map<Object?, Object?> state) => state['spareWindow'] == false;
  bool waiting(Map<Object?, Object?> state) => state['spareWaiting'] == true;
  bool shown(Map<Object?, Object?> state) =>
      state['childFirstFrames'] == 1 && state['opening'] == false;
  final ordinary = <int>[], made = <int>[], used = <int>[], ready = <int>[];
  for (var i = 0; i < 5; i++) {
    final watch = Stopwatch()..start();
    check(await openNamed(149) == true, 'spare_ordinary_open');
    await until('ordinary', shown);
    ordinary.add(watch.elapsedMilliseconds);
    await SessionWindows.closeAll('logout');
    await waitCount(0);

    await SessionWindows.channel.invokeMethod<void>('qaFocusDashboard');
    check((await snapshot())['focusOnDashboard'] == true, 'spare_focus_set');
    watch.reset();
    await prepare(149);
    made.add(watch.elapsedMilliseconds);
    final before = await until('spare_waits', waiting);
    ready.add(watch.elapsedMilliseconds);
    check(
      before['childWindows'] == 0 && before['closing'] == false,
      'spare_is_no_session_window',
    );
    check(before['spareFirstFrame'] == false, 'spare_shows_nothing');
    check(before['focusOnDashboard'] == true, 'spare_leaves_the_keyboard');
    await prepare(150); // one at a time: the first one stays
    watch.reset();
    check(await openNamed(149) == true, 'spare_open');
    final open = await until('spare_shown', shown);
    used.add(watch.elapsedMilliseconds);
    check(gone(open) && open['childWindows'] == 1, 'spare_became_the_window');
    await prepare(149);
    check(gone(await snapshot()), 'no_spare_for_an_open_window');
    check(await openNamed(149) == false, 'spare_dedup');
    await SessionWindows.closeAll('logout');
    await waitCount(0);
  }
  // Opened before its engine has come up.
  await prepare(149);
  check(await openNamed(149) == true, 'spare_open_at_once');
  await until('spare_at_once', shown);
  // The answer was no.
  await prepare(150);
  await SessionWindows.discardPrepared();
  await until('discarded', gone);
  check((await snapshot())['childWindows'] == 1, 'discard_keeps_windows');
  // Another desktop was opened.
  await prepare(150);
  check(await openNamed(151) == true, 'spare_other_desktop');
  await until('other', (state) => gone(state) && state['childWindows'] == 2);
  // Signed out with one waiting.
  await prepare(150);
  await until('waits_again', waiting);
  await SessionWindows.closeAll('logout');
  await until('signed_out', gone);
  await waitCount(0);
  // Nobody came back.
  await prepare(150);
  await until('waits_for_nobody', waiting);
  await SessionWindows.channel.invokeMethod<void>('qaExpireSpare', const {});
  await until('expired', gone);
  check(await openNamed(150) == true, 'open_after_expiry');
  await until('after_expiry', shown);
  await SessionWindows.closeAll('logout');
  await waitCount(0);
  return {
    'ordinaryOpenToFirstFrameMs': ordinary,
    'prepareHoldsLauncherMs': made,
    'prepareToWaitingMs': ready,
    'preparedOpenToFirstFrameMs': used,
  };
}

Future<void> main(List<String> args) async {
  WidgetsFlutterBinding.ensureInitialized();
  SessionWindows.listen();
  final launch = await SessionWindows.bootstrap();
  final appearance = AppAppearance();
  if (launch != null) {
    runApp(
      ThemedApp(
        appearance: appearance,
        home: launch.desktopId.startsWith('pve-5')
            ? const QaStress()
            : QaChild(launch: launch),
      ),
    );
    await SessionWindows.channel.invokeMethod<void>(
      'log',
      ProductLogEntry(DateTime.now(), LogEvent.streamStart, {
        'ok': true,
      }).toJson(),
    );
    return;
  }
  final output = args
      .singleWhere((arg) => arg.startsWith('--qa-output='))
      .substring('--qa-output='.length);
  int? asked(String name) {
    final found = args.where((arg) => arg.startsWith(name));
    return found.isEmpty ? null : int.parse(found.single.substring(name.length));
  }

  final seconds = asked('--qa-stress='), opened = asked('--qa-cycles=');
  runApp(
    ThemedApp(
      appearance: appearance,
      home: seconds == null
          ? const Scaffold(body: Text('Isolated window lifecycle QA'))
          : const QaStress(),
    ),
  );
  await WidgetsBinding.instance.endOfFrame;
  final report = <String, Object?>{
    'networkUsed': false,
    'vmChanged': false,
    'actualRemoteDesktop': false,
    'actualWindowsEngines': true,
    'processId': pid,
  };
  if (seconds != null || opened != null) {
    try {
      if (opened != null) report['cycles'] = await cycles(opened);
      if (seconds != null) report['stress'] = await stress(seconds);
      report['passed'] = true;
    } catch (error) {
      report.addAll({'passed': false, 'failure': error.toString()});
    }
    await File(output).writeAsString(jsonEncode(report), flush: true);
    await SessionWindows.closeAll('application_close');
    await waitCount(0);
    await const MethodChannelShim().close();
    return;
  }
  try {
    check((await open(149))['opened'] == true, 'stream_open');
    check((await open(150))['opened'] == true, 'second_open');
    final initial = await waitCount(2);
    check(
      initial['processId'] == pid && initial['dashboardAlive'] == true,
      'single_process',
    );
    check((await open(149))['opened'] == false, 'dedup');
    await Future<void>.delayed(const Duration(seconds: 2));
    final forwardedLogs = ProductLog.instance.entries.where(
      (entry) => entry.event == LogEvent.streamStart && entry.values['ok'] == true,
    ).length;
    check(forwardedLogs >= 2, 'child_logs_reach_dashboard');
    // Nothing live is in this window: X closes it without a question.
    await SessionWindows.channel.invokeMethod<void>('qaRequestClose', {
      'key': 'qa-149',
    });
    check(
      (await waitCount(1))['dashboardAlive'] == true,
      'close_keeps_dashboard',
    );
    await SessionWindows.closeAll('logout');
    check(
      (await waitCount(0))['dashboardAlive'] == true,
      'logout_keeps_dashboard',
    );
    for (var i = 0; i < 3; i++) {
      await open(149);
      await open(150);
      await SessionWindows.closeAll(
        'update',
      ); // includes children bootstrapping.
      await waitCount(0);
    }
    report['spareWindow'] = await spareWindow();
    final finalSnapshot = await snapshot();
    check(
      (finalSnapshot['teardownChecks'] as int) >= 8 &&
          (finalSnapshot['teardownDrainChecks'] as int) >= 7 &&
          finalSnapshot['teardownFailures'] == 0,
      'nested_teardown_drain_and_reopen_guard',
    );
    report.addAll({
      'passed': true,
      'deduplicated': true,
      'forwardedChildLogs': forwardedLogs,
      'closePreservedDashboard': true,
      'globalCloseCycles': 4,
      'finalSnapshot': finalSnapshot,
    });
  } catch (error) {
    report.addAll({
      'passed': false,
      'failureType': error.runtimeType.toString(),
      'failure': error.toString(),
    });
  }
  await File(output).writeAsString(jsonEncode(report), flush: true);
  try {
    await SessionWindows.closeAll('application_close');
    // The app ends with one still waiting.
    await prepare(149);
  } catch (_) {}
  await const MethodChannelShim().close();
}

class MethodChannelShim {
  const MethodChannelShim();
  Future<void> close() async {
    final guard = WindowCloseGuard.windows()..attach(() async {});
    await guard.close();
  }
}
