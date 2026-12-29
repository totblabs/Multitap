import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../data/server_clock.dart';
import '../data/usage_monitor.dart';
import '../l10n/l10n.dart';
import 'account_menu.dart' show AccountMonogram;
import 'app_dialog.dart';
import 'app_form.dart';
import 'app_theme.dart';
import 'korean_text.dart';

/// 모니터링 inside the app, for an administrator (the owner, 2026-12-29):
/// 지금 (who is signed in and connected now), 내역 (one day's sign-ins and
/// connections, by person, with a search) and 통계 (connected time per person
/// and per desktop). It only reads (lib/data/usage_monitor.dart).
///
/// A window on a PC; the whole screen on a phone or in a small window.
/// [current] says whether the sign-in it was opened by is still the app's:
/// once it is not, the window closes by itself, so nothing of it stays on a
/// screen that was signed out.
Future<void> showMonitoring(
  BuildContext context, {
  required UsageBrokerApi api,
  required String token,
  String? self,
  bool Function()? current,
  DateTime Function() clock = serverNow,
}) => showDialog<void>(
  context: context,
  builder: (_) => MonitoringWindow(
    api: api,
    token: token,
    self: self,
    current: current,
    clock: clock,
  ),
);

/// 연결 시간 as text: whole minutes, never rounded up to the next hour.
String usageDuration(int? ms) {
  if (ms == null || ms < 0) return '—';
  if (ms < 60000) return l10n.usageUnderMinute;
  final hours = ms ~/ 3600000, minutes = ms % 3600000 ~/ 60000;
  return hours == 0
      ? l10n.usageMinutes(minutes)
      : minutes == 0
      ? l10n.usageHours(hours)
      : l10n.usageHoursMinutes(hours, minutes);
}

String _two(int value) => value.toString().padLeft(2, '0');

/// "13:15" on this device's clock ("13:15:07" with [seconds]).
String usageClock(DateTime time, {bool seconds = false}) {
  final local = time.toLocal();
  return '${_two(local.hour)}:${_two(local.minute)}'
      '${seconds ? ':${_two(local.second)}' : ''}';
}

/// "12월 29일 (화)" / "Dec 29 (Tue)" of a server day.
String usageDayLabel(String day) {
  final names = l10n.usageWeekdays.split(',');
  final date = DateTime(
    int.parse(day.substring(0, 4)),
    UsageDay.month(day),
    UsageDay.dayOfMonth(day),
  );
  return '${formatMonthDay(date)} (${names[UsageDay.weekday(day) - 1]})';
}

/// "12월 29일 13:15" / "Dec 29 13:15" on this device's clock.
String usageDateTime(DateTime time) =>
    '${formatMonthDay(time.toLocal())} ${usageClock(time)}';

/// "Windows 1.1.108".
String usageClient(UsagePlatform platform, String? version) {
  final name = switch (platform) {
    UsagePlatform.windows => 'Windows',
    UsagePlatform.android => 'Android',
    UsagePlatform.web => l10n.usageBrowserConsole,
    UsagePlatform.unknown => null,
  };
  final text = [?name, ?version].join(' ');
  return text.isEmpty ? l10n.usageUnknown : text;
}

IconData _platformIcon(UsagePlatform platform) => switch (platform) {
  UsagePlatform.android => Icons.smartphone_rounded,
  UsagePlatform.web => Icons.language_rounded,
  _ => Icons.computer_rounded,
};

/// How a sign-in or a connection ended, in a few words.
String usageEndReason(UsageEvent event) {
  if (event.live) return l10n.usageOngoing;
  final reason = event.endReason;
  if (reason == null) {
    return event.endedAt == null ? l10n.usageNoEnd : l10n.usageEnded;
  }
  return switch (reason) {
    'logout' => l10n.usageEndLogout,
    'session_idle_timeout' => l10n.usageEndIdle,
    'pc_login_replaced' => l10n.usageEndOtherDevice,
    'expired' => l10n.usageEndExpired,
    'ended' => l10n.usageEndByServer,
    'client_stopped' => l10n.usageEndByUser,
    'client_failed' => l10n.usageEndAppError,
    'app_updated' => l10n.usageEndAppUpdated,
    'client_disconnected' => l10n.usageEndAppClosed,
    'client_timeout' => l10n.usageEndAppSilent,
    'client_error' => l10n.usageEndAppLost,
    'taken_over' => l10n.usageEndTakenOver,
    'server_stopping' => l10n.usageEndServerStop,
    'server_restart' => l10n.usageEndServerRestart,
    'authorization_revoked' => l10n.usageEndRevoked,
    'host_disconnected' => l10n.usageEndDesktopLost,
    'host_revoked' => l10n.usageEndDesktopRemoved,
    'host_maintenance' => l10n.usageEndDesktopMaintenance,
    'unknown' => l10n.usageUnknown,
    _ => l10n.usageEndError,
  };
}

String usageFailureText(UsageFailure failure) => switch (failure) {
  UsageFailure.unreachable => l10n.usageFailUnreachable,
  UsageFailure.notAdministrator => l10n.usageFailNotAdmin,
  UsageFailure.unsupported => l10n.usageFailUnsupported,
  UsageFailure.busy => l10n.usageFailBusy,
  UsageFailure.signedOut => l10n.usageFailSignedOut,
  UsageFailure.other => l10n.usageFailOther,
};

enum MonitoringTab { now, history, stats }

class MonitoringWindow extends StatefulWidget {
  const MonitoringWindow({
    super.key,
    required this.api,
    required this.token,
    this.self,
    this.current,
    this.clock = serverNow,
    this.liveInterval = const Duration(seconds: 5),
  });
  final UsageBrokerApi api;
  final String token;

  /// The login id of whoever looks: marked 나 in 지금.
  final String? self;
  final bool Function()? current;
  final DateTime Function() clock;
  final Duration liveInterval;

  @override
  State<MonitoringWindow> createState() => _MonitoringWindowState();
}

class _MonitoringWindowState extends State<MonitoringWindow>
    with WidgetsBindingObserver {
  late final UsageMonitor _monitor;
  final _query = TextEditingController();
  MonitoringTab _tab = MonitoringTab.now;

  /// 내역: only sign-ins, only connections, or both (null).
  UsageEventKind? _kind;

  /// 통계: by desktop instead of by person, and the row that is open.
  bool _byDesktop = false;
  String? _open;
  Timer? _watch;
  int _ticks = 0;
  bool _closing = false;

  /// The whole window scrolls (set while it is laid out, see [build]): a
  /// list then takes the height of its rows instead of the room that is left.
  bool _tight = false;

  /// The part of a tab that takes the room left, where there is room.
  Widget _fill(Widget child) => _tight ? child : Expanded(child: child);

  /// A tab's parts, one under another.
  Widget _page(List<Widget> children) => Column(
    crossAxisAlignment: CrossAxisAlignment.stretch,
    mainAxisSize: _tight ? MainAxisSize.min : MainAxisSize.max,
    children: children,
  );

  ScrollPhysics? get _still =>
      _tight ? const NeverScrollableScrollPhysics() : null;

  @override
  void initState() {
    super.initState();
    _monitor = UsageMonitor(
      api: widget.api,
      token: widget.token,
      liveInterval: widget.liveInterval,
      clock: widget.clock,
    )..addListener(_changed);
    _monitor.start();
    WidgetsBinding.instance.addObserver(this);
    // The sign-in this was opened by: looked at every second, because a
    // screen that was signed out must not keep showing it. Lengths that run
    // ("12분") follow the clock twice a minute.
    _watch = Timer.periodic(const Duration(seconds: 1), (_) {
      if (!mounted) return;
      if (widget.current?.call() == false) {
        _close();
      } else if (++_ticks % 30 == 0) {
        setState(() {});
      }
    });
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    _monitor.active =
        state == AppLifecycleState.resumed ||
        state == AppLifecycleState.inactive;
  }

  void _changed() {
    if (!mounted) return;
    // The sign-in ended: the app says so itself; this window just goes.
    if (_monitor.live.failure == UsageFailure.signedOut) {
      _close();
      return;
    }
    setState(() {});
  }

  void _close() {
    if (_closing || !mounted) return;
    _closing = true;
    Navigator.of(context).maybePop();
  }

  @override
  void dispose() {
    _watch?.cancel();
    WidgetsBinding.instance.removeObserver(this);
    _monitor
      ..removeListener(_changed)
      ..dispose();
    _query.dispose();
    super.dispose();
  }

  /// A search or one kind only: the model reads the chosen day to its end.
  void _looking() =>
      _monitor.wholeDay = _kind != null || _query.text.trim().isNotEmpty;

  void _select(MonitoringTab tab) {
    if (tab == _tab) return;
    setState(() => _tab = tab);
    _monitor
      ..watchHistory = tab == MonitoringTab.history
      ..watchStats = tab == MonitoringTab.stats;
    if (tab == MonitoringTab.history && _monitor.history.value == null) {
      unawaited(_monitor.readHistory());
    }
    if (tab == MonitoringTab.stats && _monitor.stats.value == null) {
      unawaited(_monitor.readStats());
    }
  }

  bool get _touch => switch (Theme.of(context).platform) {
    TargetPlatform.android || TargetPlatform.iOS => true,
    _ => false,
  };

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    final size = MediaQuery.sizeOf(context);
    final scale = MediaQuery.textScalerOf(context).scale(1);
    // A phone, or a window too small for a window inside it.
    final full = size.width / scale < 640 || size.height / scale < 520;
    final side = full ? 16.0 : 22.0;
    final content = LayoutBuilder(
      builder: (context, box) {
        final wide = (box.maxWidth - side * 2) / scale >= 620;
        // A short window, a phone on its side, large text: a list would be
        // left a strip to scroll in. There the whole window scrolls and the
        // lists are as long as what they hold.
        _tight = box.maxHeight / scale < (wide ? 420 : 560);
        final live = _monitor.live;
        final header = _header(p, side, full);
        final top = [
          // What is on screen was read before and could not be read again.
          if (live.failure case final failure? when live.value != null)
            Padding(
              padding: EdgeInsets.fromLTRB(side, 10, side, 0),
              child: AppStatusLine(
                usageFailureText(failure),
                textKey: const Key('monitoring-failure'),
                tone: AppTone.warn,
                size: 12.5,
                maxLines: 2,
              ),
            ),
          Padding(
            padding: EdgeInsets.fromLTRB(side, 14, side, 0),
            child: _tabs(),
          ),
        ];
        final tab = Padding(
          padding: EdgeInsets.fromLTRB(side, 12, side, full ? 12 : 18),
          child: switch (_tab) {
            MonitoringTab.now => _now(p, wide),
            MonitoringTab.history => _history(p, wide),
            MonitoringTab.stats => _stats(p, wide),
          },
        );
        if (!_tight) {
          return Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            children: [header, ...top, Expanded(child: tab)],
          );
        }
        // The title and its close button stay; what is under them scrolls.
        return Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          mainAxisSize: MainAxisSize.min,
          children: [
            header,
            Flexible(
              child: SingleChildScrollView(
                key: const Key('monitoring-scroll'),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  mainAxisSize: MainAxisSize.min,
                  children: [...top, tab],
                ),
              ),
            ),
          ],
        );
      },
    );
    if (full) {
      return Dialog.fullscreen(
        key: const Key('monitoring-window'),
        backgroundColor: p.tile,
        child: SafeArea(child: content),
      );
    }
    final grow = scale.clamp(1.0, 1.3);
    return Dialog(
      key: const Key('monitoring-window'),
      backgroundColor: p.tile,
      surfaceTintColor: Colors.transparent,
      insetPadding: const EdgeInsets.all(24),
      clipBehavior: Clip.antiAlias,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(18),
        side: BorderSide(color: p.tileLine),
      ),
      child: ConstrainedBox(
        constraints: BoxConstraints(maxWidth: 960 * grow, maxHeight: 720 * grow),
        child: content,
      ),
    );
  }

  // --- header ---------------------------------------------------------------

  Widget _header(AppPalette p, double side, bool full) {
    final live = _monitor.live;
    final value = live.value, failure = live.failure;
    final control = _touch ? 48.0 : 34.0;
    ButtonStyle quiet() => IconButton.styleFrom(
      foregroundColor: p.muted,
      minimumSize: Size.square(control),
      maximumSize: Size.square(control),
      padding: EdgeInsets.zero,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(10)),
    ).copyWith(side: AppButtons.focusRing(p.focus));
    return Padding(
      padding: EdgeInsets.fromLTRB(side, full ? 10 : side, side - 6, 0),
      child: Row(
        children: [
          AppToneIcon(
            icon: Icons.monitor_heart_outlined,
            tone: AppTone.neutral,
            size: full ? 34 : 44,
          ),
          SizedBox(width: full ? 10 : 14),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              mainAxisSize: MainAxisSize.min,
              children: [
                Text(
                  l10n.usageMonitoring,
                  key: const Key('monitoring-title'),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: uiText(
                    size: 17,
                    weight: FontWeight.w600,
                    color: p.ink,
                    height: 1.35,
                  ).copyWith(letterSpacing: -.2),
                ),
                const SizedBox(height: 2),
                // When what is shown was read (it stands still while the
                // server cannot be read: the line under the header says why).
                Text(
                  value != null
                      ? l10n.usageAsOf(
                          usageClock(value.checkedAt, seconds: true),
                        )
                      : failure == null
                      ? l10n.loading
                      : '',
                  key: const Key('monitoring-status'),
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: uiText(size: 13, color: p.muted).copyWith(
                    fontFeatures: const [FontFeature.tabularFigures()],
                  ),
                ),
              ],
            ),
          ),
          const SizedBox(width: 8),
          IconButton(
            key: const Key('monitoring-refresh'),
            tooltip: l10n.refresh,
            onPressed: () => unawaited(_monitor.refresh()),
            style: quiet(),
            icon: const Icon(Icons.refresh_rounded, size: 20),
          ),
          IconButton(
            key: const Key('monitoring-close'),
            tooltip: l10n.close,
            onPressed: () => Navigator.of(context).maybePop(),
            style: quiet(),
            icon: const Icon(Icons.close_rounded, size: 20),
          ),
        ],
      ),
    );
  }

  /// 지금 로그인 · 지금 접속 중 · 오늘 로그인 · 오늘 연결.
  Widget _strip(AppPalette p) {
    final live = _monitor.live.value;
    String of(int? value, String Function(Object) unit) =>
        value == null ? '—' : unit(value);
    final tiles = [
      (
        'people',
        l10n.usageSignedInNow,
        of(live?.people, l10n.usagePeople),
        Icons.person_outline_rounded,
      ),
      (
        'connected',
        l10n.usageConnectedNow,
        of(live?.connections.length, l10n.usageOpen),
        Icons.desktop_windows_outlined,
      ),
      (
        'logins',
        l10n.usageSignInsToday,
        of(live?.todayLogins, l10n.usageTimes),
        Icons.login_rounded,
      ),
      (
        'connections',
        l10n.usageConnectionsToday,
        of(live?.todayConnections, l10n.usageTimes),
        Icons.link_rounded,
      ),
    ];
    Widget tile((String, String, String, IconData) item) => Container(
      key: Key('monitoring-tile-${item.$1}'),
      padding: const EdgeInsets.fromLTRB(12, 9, 12, 10),
      decoration: BoxDecoration(
        color: p.tileWell,
        borderRadius: BorderRadius.circular(12),
        border: Border.all(color: p.tileLine),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        mainAxisSize: MainAxisSize.min,
        children: [
          Row(
            children: [
              Icon(item.$4, size: 14, color: p.muted),
              const SizedBox(width: 5),
              Flexible(
                child: Text(
                  item.$2,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: uiText(size: 12, weight: FontWeight.w600, color: p.muted),
                ),
              ),
            ],
          ),
          const SizedBox(height: 3),
          Text(
            item.$3,
            key: Key('monitoring-value-${item.$1}'),
            maxLines: 1,
            style: uiText(
              size: 20,
              weight: FontWeight.w700,
              color: p.ink,
              height: 1.3,
            ).copyWith(fontFeatures: const [FontFeature.tabularFigures()]),
          ),
        ],
      ),
    );
    return LayoutBuilder(
      builder: (context, box) {
        final scale = MediaQuery.textScalerOf(context).scale(1);
        Widget row(List<(String, String, String, IconData)> items) => Row(
          children: [
            for (final (index, item) in items.indexed) ...[
              if (index > 0) const SizedBox(width: 8),
              Expanded(child: tile(item)),
            ],
          ],
        );
        // Four in a row; two and two where four would cut their names.
        if (box.maxWidth / scale >= 640) return row(tiles);
        return Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            row(tiles.sublist(0, 2)),
            const SizedBox(height: 8),
            row(tiles.sublist(2)),
          ],
        );
      },
    );
  }

  Widget _tabs() => Align(
    alignment: Alignment.centerLeft,
    child: SegmentedButton<MonitoringTab>(
      key: const Key('monitoring-tabs'),
      showSelectedIcon: false,
      segments: [
        ButtonSegment(
          value: MonitoringTab.now,
          label: Text(l10n.usageTabNow, key: const Key('monitoring-tab-now')),
        ),
        ButtonSegment(
          value: MonitoringTab.history,
          label: Text(
            l10n.usageTabHistory,
            key: const Key('monitoring-tab-history'),
          ),
        ),
        ButtonSegment(
          value: MonitoringTab.stats,
          label: Text(
            l10n.usageTabStats,
            key: const Key('monitoring-tab-stats'),
          ),
        ),
      ],
      selected: {_tab},
      onSelectionChanged: (value) => _select(value.first),
    ),
  );

  // --- shared pieces --------------------------------------------------------

  Widget _well(AppPalette p, {required Widget child}) => DecoratedBox(
    decoration: BoxDecoration(
      color: p.tileWell,
      borderRadius: BorderRadius.circular(12),
      border: Border.all(color: p.tileLine),
    ),
    child: ClipRRect(borderRadius: BorderRadius.circular(12), child: child),
  );

  /// Nothing to show: still reading, a failure with 다시 시도, or a plain line.
  Widget _state(
    AppPalette p, {
    UsageFailure? failure,
    String? text,
    VoidCallback? onRetry,
    Key? key,
  }) {
    Widget sized(Widget child) =>
        _tight ? SizedBox(height: 180, child: child) : child;
    if (failure == null && text == null) {
      return sized(
        const Center(
          key: Key('monitoring-loading'),
          child: SizedBox.square(
            dimension: 26,
            child: CircularProgressIndicator(strokeWidth: 2.6),
          ),
        ),
      );
    }
    return sized(Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Icon(
              failure != null
                  ? Icons.cloud_off_outlined
                  : Icons.inbox_outlined,
              size: 30,
              color: p.disabled,
            ),
            const SizedBox(height: 10),
            KeepAllText(
              failure != null ? usageFailureText(failure) : text!,
              key: key ?? const Key('monitoring-empty'),
              textAlign: TextAlign.center,
              style: uiText(size: 13.5, color: p.muted, height: 1.6),
            ),
            if (failure != null &&
                onRetry != null &&
                failure != UsageFailure.notAdministrator &&
                failure != UsageFailure.unsupported) ...[
              const SizedBox(height: 14),
              OutlinedButton(
                key: const Key('monitoring-retry'),
                onPressed: onRetry,
                style: AppButtons.outlined(p),
                child: Text(l10n.tryAgain),
              ),
            ],
          ],
        ),
      ),
    ));
  }

  /// One quiet line under a list.
  Widget _note(AppPalette p, String text, {Key? key}) => Padding(
    padding: const EdgeInsets.only(top: 8),
    child: Row(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        Padding(
          padding: const EdgeInsets.only(top: 2),
          child: Icon(Icons.info_outline_rounded, size: 14, color: p.faintText),
        ),
        const SizedBox(width: 6),
        Expanded(
          child: KeepAllText(
            text,
            key: key,
            style: uiText(size: 12, color: p.faintText, height: 1.5),
          ),
        ),
      ],
    ),
  );

  /// The days are the server's: said only where this device's clock is in
  /// another time zone.
  String? get _zoneNote {
    final live = _monitor.live.value;
    if (live == null) return null;
    if (widget.clock().timeZoneOffset.inMinutes == live.utcOffsetMinutes) {
      return null;
    }
    final offset = live.utcOffsetMinutes;
    final zone =
        live.timeZone ??
        'UTC${offset < 0 ? '-' : '+'}${_two(offset.abs() ~/ 60)}:${_two(offset.abs() % 60)}';
    return l10n.usageZoneNote(zone);
  }

  Widget _dot(Color color) => Container(
    width: 7,
    height: 7,
    decoration: BoxDecoration(color: color, shape: BoxShape.circle),
  );

  TextStyle _figures(TextStyle style) =>
      style.copyWith(fontFeatures: const [FontFeature.tabularFigures()]);

  // --- 지금 -------------------------------------------------------------------

  Widget _now(AppPalette p, bool wide) {
    final read = _monitor.live, live = read.value;
    final persons = live?.persons ?? const <UsagePerson>[];
    final now = widget.clock();
    return _page([
      _strip(p),
      const SizedBox(height: 12),
      _fill(
        live == null
            ? _state(
                p,
                failure: read.failure,
                onRetry: () => unawaited(_monitor.readLive()),
              )
            : persons.isEmpty
            ? _state(p, text: l10n.usageNobodySignedIn)
            : ListView.separated(
                key: const Key('monitoring-now'),
                shrinkWrap: _tight,
                physics: _still,
                itemCount: persons.length,
                separatorBuilder: (_, _) => const SizedBox(height: 8),
                itemBuilder: (context, index) =>
                    _person(p, persons[index], now, wide),
              ),
      ),
      if (persons.isNotEmpty)
        _note(p, l10n.usageStaysNote, key: const Key('monitoring-now-note')),
    ]);
  }

  String _elapsed(DateTime? since, DateTime now) => since == null
      ? '—'
      : usageDuration(math.max(0, now.difference(since).inMilliseconds));

  Widget _person(AppPalette p, UsagePerson person, DateTime now, bool wide) {
    final name = person.account ?? l10n.usageUnknownAccount;
    final busy = person.connections.isNotEmpty;
    final self = person.account != null && person.account == widget.self;
    return _well(
      p,
      child: Padding(
        key: ValueKey('monitoring-person-$name'),
        padding: const EdgeInsets.fromLTRB(12, 10, 12, 10),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          mainAxisSize: MainAxisSize.min,
          children: [
            Row(
              children: [
                // The name follows: its first letter is not read before it.
                ExcludeSemantics(
                  child: AccountMonogram(label: name, size: 30, neutral: !busy),
                ),
                const SizedBox(width: 10),
                Expanded(
                  child: Row(
                    children: [
                      Flexible(
                        child: Text(
                          name,
                          maxLines: 1,
                          overflow: TextOverflow.ellipsis,
                          style: uiText(
                            size: 14.5,
                            weight: FontWeight.w600,
                            color: p.ink,
                          ),
                        ),
                      ),
                      if (self) ...[
                        const SizedBox(width: 6),
                        Container(
                          key: const Key('monitoring-me'),
                          padding: const EdgeInsets.symmetric(
                            horizontal: 7,
                            vertical: 1,
                          ),
                          decoration: BoxDecoration(
                            color: p.quiet,
                            borderRadius: BorderRadius.circular(999),
                          ),
                          child: Text(
                            l10n.usageMe,
                            style: uiText(
                              size: 11.5,
                              weight: FontWeight.w600,
                              color: p.muted,
                            ),
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
                const SizedBox(width: 8),
                _dot(busy ? p.green : p.disabled),
                const SizedBox(width: 6),
                Text(
                  busy ? l10n.usageStateConnected : l10n.usageStateSignedIn,
                  maxLines: 1,
                  style: uiText(
                    size: 12.5,
                    weight: FontWeight.w600,
                    color: busy ? p.green : p.muted,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 4),
            for (final connection in person.connections)
              _liveLine(
                p,
                wide: wide,
                icon: Icons.desktop_windows_outlined,
                iconColor: p.green,
                title: connection.desktopName,
                details: [
                  usageClient(connection.platform, connection.version),
                  ?connection.address,
                ].join(' · '),
                since: connection.since,
                now: now,
                waiting: !connection.ready,
              ),
            for (final login in person.logins)
              _liveLine(
                p,
                wide: wide,
                icon: _platformIcon(login.platform),
                iconColor: p.muted,
                title: l10n.usageKindLogin,
                details: [
                  usageClient(login.platform, login.version),
                  ?login.address,
                ].join(' · '),
                since: login.since,
                now: now,
              ),
          ],
        ),
      ),
    );
  }

  /// One connection or one sign-in under a person: what, by which app from
  /// where, since when and for how long. Two lines where one is too narrow.
  Widget _liveLine(
    AppPalette p, {
    required bool wide,
    required IconData icon,
    required Color iconColor,
    required String title,
    required String details,
    required DateTime? since,
    required DateTime now,
    bool waiting = false,
  }) {
    final from = since == null ? null : l10n.usageSince(usageClock(since));
    final length = waiting ? l10n.usagePreparing : _elapsed(since, now);
    final titleStyle = uiText(size: 13.5, weight: FontWeight.w600, color: p.ink);
    final quiet = _figures(uiText(size: 12.5, color: p.muted));
    final strong = _figures(
      uiText(size: 12.5, weight: FontWeight.w600, color: p.ink2),
    );
    Widget cut(String text, TextStyle style, {TextAlign? align}) => Text(
      text,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      textAlign: align,
      style: style,
    );
    if (wide) {
      return Padding(
        padding: const EdgeInsets.only(left: 40, top: 5),
        child: Row(
          children: [
            Icon(icon, size: 16, color: iconColor),
            const SizedBox(width: 8),
            Expanded(flex: 5, child: cut(title, titleStyle)),
            const SizedBox(width: 10),
            Expanded(flex: 7, child: cut(details, quiet)),
            const SizedBox(width: 10),
            if (from != null) ...[cut(from, quiet), const SizedBox(width: 10)],
            ConstrainedBox(
              constraints: const BoxConstraints(minWidth: 84),
              child: cut(length, strong, align: TextAlign.right),
            ),
          ],
        ),
      );
    }
    return Padding(
      padding: const EdgeInsets.only(left: 40, top: 6),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        mainAxisSize: MainAxisSize.min,
        children: [
          // The name, then since when and for how long: side by side where
          // both fit, the times under the name where they do not (a long
          // name, large text). Nothing of either is cut for the other.
          Wrap(
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            spacing: 8,
            runSpacing: 1,
            children: [
              Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Icon(icon, size: 16, color: iconColor),
                  const SizedBox(width: 8),
                  Flexible(child: cut(title, titleStyle)),
                ],
              ),
              Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  if (from != null) ...[
                    Flexible(child: cut(from, quiet)),
                    const SizedBox(width: 8),
                  ],
                  Flexible(child: cut(length, strong)),
                ],
              ),
            ],
          ),
          Padding(
            padding: const EdgeInsets.only(left: 24, top: 1),
            child: cut(details, quiet),
          ),
        ],
      ),
    );
  }

  // --- 내역 -------------------------------------------------------------------

  Future<void> _pickDay() async {
    DateTime date(String day) => DateTime(
      int.parse(day.substring(0, 4)),
      UsageDay.month(day),
      UsageDay.dayOfMonth(day),
    );
    final picked = await showDatePicker(
      context: context,
      initialDate: date(_monitor.day),
      firstDate: date(_monitor.firstDay),
      lastDate: date(_monitor.today),
      helpText: l10n.usagePickDate,
    );
    if (picked == null || !mounted) return;
    _monitor.chooseDay(
      '${picked.year.toString().padLeft(4, '0')}-${_two(picked.month)}-${_two(picked.day)}',
    );
  }

  Widget _history(AppPalette p, bool wide) {
    final monitor = _monitor;
    final control = AppField.height(context);
    final day = monitor.day, today = monitor.onToday;
    ButtonStyle step() => IconButton.styleFrom(
      foregroundColor: p.ink2,
      disabledForegroundColor: p.disabled,
      minimumSize: Size.square(control),
      maximumSize: Size.square(control),
      padding: EdgeInsets.zero,
      shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(10)),
    ).copyWith(side: AppButtons.focusRing(p.focus));
    final stepper = Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        IconButton(
          key: const Key('monitoring-previous-day'),
          tooltip: l10n.usagePreviousDay,
          onPressed: day.compareTo(monitor.firstDay) <= 0
              ? null
              : () => monitor.chooseDay(UsageDay.shift(day, -1)),
          style: step(),
          icon: const Icon(Icons.chevron_left_rounded, size: 22),
        ),
        Flexible(
          child: Tooltip(
            message: l10n.usagePickDate,
            child: TextButton.icon(
              key: const Key('monitoring-day'),
              onPressed: () => unawaited(_pickDay()),
              style: AppButtons.outlined(p).copyWith(
                minimumSize: WidgetStatePropertyAll(Size(0, control)),
                padding: const WidgetStatePropertyAll(
                  EdgeInsets.symmetric(horizontal: 12),
                ),
                textStyle: WidgetStatePropertyAll(
                  _figures(uiText(size: 13.5, weight: FontWeight.w600)),
                ),
              ),
              icon: const Icon(Icons.calendar_today_outlined, size: 15),
              label: Text(
                today
                    ? l10n.usageTodayDay(usageDayLabel(day))
                    : usageDayLabel(day),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
              ),
            ),
          ),
        ),
        IconButton(
          key: const Key('monitoring-next-day'),
          tooltip: l10n.usageNextDay,
          onPressed: today
              ? null
              : () => monitor.chooseDay(UsageDay.shift(day, 1)),
          style: step(),
          icon: const Icon(Icons.chevron_right_rounded, size: 22),
        ),
        if (!today)
          TextButton(
            key: const Key('monitoring-today'),
            onPressed: () => monitor.chooseDay(null),
            style: AppButtons.link(p).copyWith(
              minimumSize: WidgetStatePropertyAll(Size(0, control)),
            ),
            child: Text(l10n.today),
          ),
      ],
    );
    final search = TextField(
      key: const Key('monitoring-search'),
      controller: _query,
      onChanged: (_) => setState(_looking),
      style: uiText(size: 14, color: p.ink),
      textInputAction: TextInputAction.search,
      decoration: AppField.decoration(
        context,
        hint: l10n.usageSearchHint,
        prefixIcon: const Icon(Icons.search_rounded, size: 18),
        suffixIcon: _query.text.isEmpty
            ? null
            : IconButton(
                key: const Key('monitoring-search-clear'),
                tooltip: l10n.clear,
                onPressed: () => setState(() {
                  _query.clear();
                  _looking();
                }),
                icon: const Icon(Icons.close_rounded, size: 17),
              ),
      ),
    );
    final kinds = SegmentedButton<UsageEventKind?>(
      key: const Key('monitoring-kinds'),
      showSelectedIcon: false,
      segments: [
        ButtonSegment(value: null, label: Text(l10n.all)),
        ButtonSegment(
          value: UsageEventKind.login,
          label: Text(l10n.usageKindLogin),
        ),
        ButtonSegment(
          value: UsageEventKind.connection,
          label: Text(l10n.usageKindConnection),
        ),
      ],
      selected: {_kind},
      onSelectionChanged: (value) => setState(() {
        _kind = value.first;
        _looking();
      }),
    );

    // The whole day's counts per person stay while one person is shown.
    final counts = monitor.dayCounts;
    final accounts = counts?.accounts ?? const <UsageAccountCount>[];
    final total = counts == null ? null : counts.logins + counts.connections;
    final chosen = monitor.who;
    final mine = chosen == null
        ? null
        : accounts.where((entry) => entry.account == chosen).firstOrNull;

    final read = monitor.history;
    final Widget list;
    if (read.value == null) {
      list = _state(
        p,
        failure: read.failure,
        onRetry: () => unawaited(monitor.readHistory()),
      );
    } else {
      final shown = monitor.events
          .where(
            (event) =>
                (_kind == null || event.kind == _kind) &&
                event.matches(_query.text),
          )
          .toList();
      final filtered = _kind != null || _query.text.trim().isNotEmpty;
      final logins = mine?.logins ?? counts?.logins;
      final connections = mine?.connections ?? counts?.connections;
      final now = widget.clock();
      list = _page([
          Padding(
            padding: const EdgeInsets.fromLTRB(2, 0, 2, 6),
            child: Text(
              [
                l10n.usageEntries(shown.length),
                if (!filtered && logins != null && connections != null)
                  l10n.usageCounts(logins, connections),
              ].join(' · '),
              key: const Key('monitoring-history-count'),
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: _figures(
                uiText(size: 12.5, weight: FontWeight.w600, color: p.muted),
              ),
            ),
          ),
          _fill(
            // Nothing found yet in a day that is still being read to its
            // end: the wait is shown, not "nothing fits".
            shown.isEmpty && monitor.readingWholeDay
                ? _state(p)
                : shown.isEmpty
                ? _state(
                    p,
                    text: monitor.events.isEmpty
                        ? l10n.usageNoEventsDay
                        : l10n.usageNoMatch,
                  )
                : _well(
                    p,
                    child: ListView.builder(
                      key: const Key('monitoring-history'),
                      shrinkWrap: _tight,
                      physics: _still,
                      itemCount: shown.length + (monitor.historyMore ? 1 : 0),
                      itemBuilder: (context, index) => index == shown.length
                          ? _moreButton(p)
                          : _event(p, shown[index], index, now, wide),
                    ),
                  ),
          ),
          // A day with more records than are read: the list ends, and why.
          if (monitor.historyCapped)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: AppStatusLine(
                l10n.usageHistoryCapped(monitor.events.length),
                key: const Key('monitoring-history-capped'),
                tone: AppTone.warn,
                size: 12.5,
              ),
            ),
          if (read.failure != null && _monitor.live.failure == null)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: AppStatusLine(
                usageFailureText(read.failure!),
                tone: AppTone.warn,
                size: 12.5,
                maxLines: 2,
              ),
            ),
        ]);
    }

    final notes = [
      _note(p, l10n.usageAwayNote, key: const Key('monitoring-history-note')),
      if (_zoneNote case final zone?)
        _note(p, zone, key: const Key('monitoring-zone-note')),
    ];
    if (wide) {
      return _page([
        Row(
          children: [
            stepper,
            const SizedBox(width: 12),
            Expanded(child: search),
            const SizedBox(width: 12),
            kinds,
          ],
        ),
        const SizedBox(height: 12),
        // 사용자별 beside the list; as a menu above it where the window
        // scrolls as a whole (a list beside a list has no height there).
        if (_tight) ...[
          Align(
            alignment: Alignment.centerLeft,
            child: SizedBox(
              width: 280,
              child: _whoMenu(p, accounts, total, chosen),
            ),
          ),
          const SizedBox(height: 10),
          list,
        ] else
          Expanded(
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                SizedBox(
                  width: 196,
                  child: _whoList(p, accounts, total, chosen),
                ),
                const SizedBox(width: 12),
                Expanded(child: list),
              ],
            ),
          ),
        ...notes,
      ]);
    }
    return _page([
      Align(alignment: Alignment.centerLeft, child: stepper),
      const SizedBox(height: 8),
      search,
      const SizedBox(height: 8),
      // Whose, and which kind: two menus in one row (three names side by
      // side do not fit a phone in every language).
      Row(
        children: [
          Expanded(child: _whoMenu(p, accounts, total, chosen)),
          const SizedBox(width: 8),
          Flexible(child: _kindMenu(p)),
        ],
      ),
      const SizedBox(height: 10),
      _fill(list),
      ...notes,
    ]);
  }

  /// 사용자별, at the left of a wide window: everyone, then each person of
  /// the day with how many sign-ins and connections they have.
  Widget _whoList(
    AppPalette p,
    List<UsageAccountCount> accounts,
    int? total,
    String? chosen,
  ) {
    Widget row(String? account, String label, int? count) {
      final selected = account == chosen;
      return Padding(
        padding: const EdgeInsets.fromLTRB(6, 2, 6, 2),
        child: Material(
          color: selected ? p.quiet : Colors.transparent,
          borderRadius: BorderRadius.circular(9),
          clipBehavior: Clip.antiAlias,
          child: InkWell(
            key: ValueKey('monitoring-who-${account ?? '*'}'),
            onTap: () => _monitor.chooseWho(account),
            hoverColor: p.hover,
            child: Padding(
              padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 8),
              child: Row(
                children: [
                  Expanded(
                    child: Text(
                      label,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: uiText(
                        size: 13.5,
                        weight: selected ? FontWeight.w600 : FontWeight.w500,
                        color: selected ? p.ink : p.ink2,
                      ),
                    ),
                  ),
                  if (count != null) ...[
                    const SizedBox(width: 8),
                    Text(
                      '$count',
                      style: _figures(
                        uiText(
                          size: 12,
                          weight: FontWeight.w600,
                          color: selected ? p.ink : p.muted,
                        ),
                      ),
                    ),
                  ],
                ],
              ),
            ),
          ),
        ),
      );
    }

    return _well(
      p,
      child: ListView(
        key: const Key('monitoring-who'),
        padding: const EdgeInsets.symmetric(vertical: 6),
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 4, 16, 6),
            child: Text(l10n.usageByUser, style: AppField.labelStyle(p)),
          ),
          row(null, l10n.all, total),
          for (final entry in accounts)
            row(entry.account, entry.account, entry.total),
          // Somebody chosen who has nothing on this day (any more).
          if (chosen != null &&
              !accounts.any((entry) => entry.account == chosen))
            row(chosen, chosen, 0),
        ],
      ),
    );
  }

  /// The same choice as a menu, where there is no room for the list.
  Widget _whoMenu(
    AppPalette p,
    List<UsageAccountCount> accounts,
    int? total,
    String? chosen,
  ) {
    final control = AppField.height(context);
    final count = chosen == null
        ? total
        : accounts
              .where((entry) => entry.account == chosen)
              .firstOrNull
              ?.total;
    final label = chosen == null
        ? (count == null ? l10n.all : l10n.usageEveryone(count))
        : l10n.usageAccountCount(chosen, count ?? 0);
    return PopupMenuButton<String>(
      key: const Key('monitoring-who-menu'),
      tooltip: l10n.usageByUser,
      position: PopupMenuPosition.under,
      onSelected: (value) => _monitor.chooseWho(value.isEmpty ? null : value),
      itemBuilder: (context) => [
        PopupMenuItem(
          value: '',
          child: Text(total == null ? l10n.all : l10n.usageEveryone(total)),
        ),
        for (final entry in accounts)
          PopupMenuItem(
            value: entry.account,
            child: Text(
              l10n.usageAccountCount(entry.account, entry.total),
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
            ),
          ),
      ],
      child: Container(
        height: control,
        padding: const EdgeInsets.symmetric(horizontal: 12),
        decoration: BoxDecoration(
          color: p.tileWell,
          borderRadius: BorderRadius.circular(12),
          border: Border.all(color: p.tileLine),
        ),
        child: Row(
          children: [
            Icon(Icons.person_outline_rounded, size: 17, color: p.muted),
            const SizedBox(width: 8),
            Expanded(
              child: Text(
                label,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: uiText(size: 13.5, weight: FontWeight.w600, color: p.ink),
              ),
            ),
            Icon(Icons.expand_more_rounded, size: 18, color: p.muted),
          ],
        ),
      ),
    );
  }

  String _kindName(UsageEventKind? kind) => switch (kind) {
    null => l10n.all,
    UsageEventKind.login => l10n.usageKindLogin,
    UsageEventKind.connection => l10n.usageKindConnection,
  };

  /// 전체 · 로그인 · 연결 as a menu, where there is no room for the three.
  Widget _kindMenu(AppPalette p) {
    final control = AppField.height(context);
    return PopupMenuButton<int>(
      key: const Key('monitoring-kind-menu'),
      tooltip: l10n.usageKindFilter,
      position: PopupMenuPosition.under,
      onSelected: (value) => setState(() {
        _kind = value == 0 ? null : UsageEventKind.values[value - 1];
        _looking();
      }),
      itemBuilder: (context) => [
        PopupMenuItem(value: 0, child: Text(_kindName(null))),
        for (final kind in UsageEventKind.values)
          PopupMenuItem(value: kind.index + 1, child: Text(_kindName(kind))),
      ],
      child: Container(
        height: control,
        padding: const EdgeInsets.symmetric(horizontal: 12),
        decoration: BoxDecoration(
          color: p.tileWell,
          borderRadius: BorderRadius.circular(12),
          border: Border.all(color: p.tileLine),
        ),
        child: Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            Flexible(
              child: Text(
                _kindName(_kind),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: uiText(size: 13.5, weight: FontWeight.w600, color: p.ink),
              ),
            ),
            const SizedBox(width: 6),
            Icon(Icons.expand_more_rounded, size: 18, color: p.muted),
          ],
        ),
      ),
    );
  }

  Widget _moreButton(AppPalette p) => Padding(
    padding: const EdgeInsets.all(10),
    child: Center(
      child: OutlinedButton(
        key: const Key('monitoring-more'),
        onPressed: _monitor.historyReadingMore
            ? null
            : () => unawaited(_monitor.readMoreHistory()),
        style: AppButtons.outlined(p).copyWith(
          minimumSize: WidgetStatePropertyAll(Size(0, _touch ? 48 : 36)),
        ),
        child: Text(
          _monitor.historyReadingMore ? l10n.loading : l10n.usageShowMore,
        ),
      ),
    ),
  );

  /// One sign-in or connection of the day: who, what (the desktop, the app
  /// and the address), from when to when, how long and how it ended.
  Widget _event(AppPalette p, UsageEvent event, int index, DateTime now, bool wide) {
    final login = event.kind == UsageEventKind.login;
    final tone = event.live ? p.green : (login ? p.muted : p.blue);
    final name = event.account ?? l10n.usageUnknownAccount;
    final what = [
      // Where there is no room for the kind beside the name it leads here
      // (a connection is known by its desktop).
      if (login && !wide) l10n.usageKindLogin,
      if (!login) event.desktopName ?? event.desktopId ?? '—',
      event.older && event.platform == UsagePlatform.unknown
          ? l10n.usageOlderRecord
          : usageClient(event.platform, event.version),
      ?event.address,
    ].join(' · ');
    final end = event.endedAt;
    final sameDay =
        end == null ||
        (end.toLocal().year == event.startedAt.toLocal().year &&
            end.toLocal().month == event.startedAt.toLocal().month &&
            end.toLocal().day == event.startedAt.toLocal().day);
    final span =
        '${usageClock(event.startedAt)} ~ '
        '${event.live
            ? l10n.usageTabNow
            : end == null
            ? '?'
            : sameDay
            ? usageClock(end)
            : usageDateTime(end)}';
    final length = event.live
        ? usageDuration(
            math.max(0, now.difference(event.startedAt).inMilliseconds),
          )
        : event.durationMs == null
        ? null
        : usageDuration(event.durationMs);
    final ending = [
      usageEndReason(event),
      if (event.estimated && !event.live) l10n.usageEstimated,
    ].join(' · ');
    Widget cut(String text, TextStyle style, {TextAlign? align}) => Text(
      text,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      textAlign: align,
      style: style,
    );
    final kind = Container(
      padding: const EdgeInsets.symmetric(horizontal: 6, vertical: 1),
      decoration: BoxDecoration(
        color: p.quiet,
        borderRadius: BorderRadius.circular(999),
      ),
      child: Text(
        login ? l10n.usageKindLogin : l10n.usageKindConnection,
        maxLines: 1,
        style: uiText(size: 11.5, weight: FontWeight.w600, color: p.muted),
      ),
    );
    final mark = Container(
      width: 34,
      height: 34,
      alignment: Alignment.center,
      decoration: BoxDecoration(
        color: tone.withValues(alpha: p.dark ? .16 : .11),
        borderRadius: BorderRadius.circular(10),
      ),
      child: Icon(
        login ? Icons.login_rounded : Icons.desktop_windows_outlined,
        size: 18,
        color: tone,
      ),
    );
    final title = Row(
      children: [
        Flexible(
          child: cut(
            name,
            uiText(size: 14, weight: FontWeight.w600, color: p.ink),
          ),
        ),
        const SizedBox(width: 6),
        kind,
      ],
    );
    final quiet = _figures(uiText(size: 12.5, color: p.muted));
    final time = _figures(
      uiText(size: 13, weight: FontWeight.w600, color: p.ink2),
    );
    final state = _figures(
      uiText(
        size: 12.5,
        weight: event.live ? FontWeight.w600 : FontWeight.w400,
        color: event.live ? p.green : p.muted,
      ),
    );
    final tail = [?length, ending].join(' · ');
    return Container(
      key: ValueKey(
        'monitoring-event-${event.kind.name}-${event.startedAt.millisecondsSinceEpoch}-$index',
      ),
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 9),
      decoration: BoxDecoration(
        border: index == 0 ? null : Border(top: BorderSide(color: p.tileLine)),
      ),
      child: wide
          ? Row(
              children: [
                mark,
                const SizedBox(width: 12),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    mainAxisSize: MainAxisSize.min,
                    children: [title, const SizedBox(height: 2), cut(what, quiet)],
                  ),
                ),
                const SizedBox(width: 12),
                Column(
                  crossAxisAlignment: CrossAxisAlignment.end,
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    cut(span, time),
                    const SizedBox(height: 2),
                    cut(tail, state),
                  ],
                ),
              ],
            )
          : Row(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                mark,
                const SizedBox(width: 10),
                Expanded(
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Wrap(
                        alignment: WrapAlignment.spaceBetween,
                        crossAxisAlignment: WrapCrossAlignment.center,
                        spacing: 8,
                        runSpacing: 1,
                        children: [
                          cut(
                            name,
                            uiText(
                              size: 14,
                              weight: FontWeight.w600,
                              color: p.ink,
                            ),
                          ),
                          cut(span, time),
                        ],
                      ),
                      const SizedBox(height: 2),
                      cut(what, quiet),
                      const SizedBox(height: 1),
                      Text(
                        tail,
                        maxLines: 2,
                        overflow: TextOverflow.ellipsis,
                        style: state,
                      ),
                    ],
                  ),
                ),
              ],
            ),
    );
  }

  // --- 통계 -------------------------------------------------------------------

  Widget _stats(AppPalette p, bool wide) {
    final monitor = _monitor;
    final ranges = SegmentedButton<UsageRange>(
      key: const Key('monitoring-range'),
      showSelectedIcon: false,
      segments: [
        ButtonSegment(value: UsageRange.today, label: Text(l10n.today)),
        ButtonSegment(value: UsageRange.week, label: Text(l10n.usageDays7)),
        ButtonSegment(value: UsageRange.month, label: Text(l10n.usageDays30)),
      ],
      selected: {monitor.range},
      onSelectionChanged: (value) {
        setState(() => _open = null);
        monitor.chooseRange(value.first);
      },
    );
    final kinds = SegmentedButton<bool>(
      key: const Key('monitoring-stat-kind'),
      showSelectedIcon: false,
      segments: [
        ButtonSegment(value: false, label: Text(l10n.usageByUser)),
        ButtonSegment(value: true, label: Text(l10n.usageByDesktop)),
      ],
      selected: {_byDesktop},
      onSelectionChanged: (value) => setState(() {
        _byDesktop = value.first;
        _open = null;
      }),
    );
    final (from, to) = monitor.span;
    final period = from == to
        ? usageDayLabel(from)
        : '${usageDayLabel(from)} ~ ${usageDayLabel(to)}';

    final read = monitor.stats, data = read.value;
    final Widget body;
    if (data == null) {
      body = _state(
        p,
        failure: read.failure,
        onRetry: () => unawaited(monitor.readStats()),
      );
    } else {
      final rows = _byDesktop ? data.desktops : data.users;
      // 데스크톱별 adds up what it lists; 사용자별 is everything.
      final time = _byDesktop
          ? rows.fold<int>(0, (sum, row) => sum + row.connectedMs)
          : data.total.connectedMs;
      final connections = _byDesktop
          ? rows.fold<int>(0, (sum, row) => sum + row.connections)
          : data.total.connections;
      final top = rows.fold<int>(0, (m, row) => math.max(m, row.connectedMs));
      body = _page([
          Padding(
            padding: const EdgeInsets.fromLTRB(2, 0, 2, 6),
            child: Text(
              _byDesktop
                  ? l10n.usageTotalDesktops(usageDuration(time), connections)
                  : l10n.usageTotalUsers(
                      usageDuration(time),
                      connections,
                      data.total.logins,
                    ),
              key: const Key('monitoring-stats-total'),
              maxLines: wide ? 1 : 2,
              overflow: TextOverflow.ellipsis,
              style: _figures(
                uiText(size: 12.5, weight: FontWeight.w600, color: p.muted),
              ),
            ),
          ),
          _fill(
            rows.isEmpty
                ? _state(p, text: l10n.usageNoRecordsPeriod)
                : _well(
                    p,
                    child: ListView.builder(
                      key: const Key('monitoring-stats'),
                      shrinkWrap: _tight,
                      physics: _still,
                      itemCount: rows.length,
                      itemBuilder: (context, index) =>
                          _rank(p, rows[index], index, top, data.days),
                    ),
                  ),
          ),
          if (data.truncated)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: AppStatusLine(
                l10n.usageTruncated,
                tone: AppTone.warn,
                size: 12.5,
              ),
            ),
          if (read.failure != null && _monitor.live.failure == null)
            Padding(
              padding: const EdgeInsets.only(top: 8),
              child: AppStatusLine(
                usageFailureText(read.failure!),
                tone: AppTone.warn,
                size: 12.5,
                maxLines: 2,
              ),
            ),
        ]);
    }
    final periodText = Text(
      period,
      key: const Key('monitoring-period'),
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: _figures(uiText(size: 12.5, color: p.muted)),
    );
    return _page([
      if (wide)
        Row(
          children: [
            ranges,
            const SizedBox(width: 12),
            kinds,
            const SizedBox(width: 12),
            Expanded(
              child: Align(alignment: Alignment.centerRight, child: periodText),
            ),
          ],
        )
      else ...[
        Align(alignment: Alignment.centerLeft, child: ranges),
        const SizedBox(height: 8),
        Align(alignment: Alignment.centerLeft, child: kinds),
        const SizedBox(height: 6),
        periodText,
      ],
      const SizedBox(height: 10),
      _fill(body),
      _note(p, l10n.usageAwayNote, key: const Key('monitoring-stats-note')),
      if (_zoneNote case final zone?)
        _note(p, zone, key: const Key('monitoring-zone-note')),
    ]);
  }

  /// One person or desktop: its connected time as a bar against the longest,
  /// and, opened, its days and (a desktop) who used it.
  Widget _rank(AppPalette p, UsageRank row, int index, int top, List<String> days) {
    final key = row.key ?? '';
    final name = row.name ?? l10n.usageUnknownAccount;
    final open = _open == key;
    final note = _byDesktop
        ? l10n.usageRankDesktop(row.connections, row.users.length)
        : l10n.usageRankUser(row.connections, row.logins);
    final share = top <= 0 ? 0.0 : (row.connectedMs / top).clamp(0.0, 1.0);
    return DecoratedBox(
      decoration: BoxDecoration(
        border: index == 0 ? null : Border(top: BorderSide(color: p.tileLine)),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        mainAxisSize: MainAxisSize.min,
        children: [
          Material(
            color: open ? p.quiet.withValues(alpha: .6) : Colors.transparent,
            child: InkWell(
              key: ValueKey('monitoring-rank-$key'),
              onTap: () => setState(() => _open = open ? null : key),
              hoverColor: p.hover,
              child: Padding(
                padding: const EdgeInsets.fromLTRB(12, 10, 8, 10),
                child: Row(
                  children: [
                    Expanded(
                      child: Column(
                        crossAxisAlignment: CrossAxisAlignment.stretch,
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          Row(
                            children: [
                              Expanded(
                                child: Text(
                                  name,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: uiText(
                                    size: 14,
                                    weight: FontWeight.w600,
                                    color: p.ink,
                                  ),
                                ),
                              ),
                              const SizedBox(width: 10),
                              Text(
                                usageDuration(row.connectedMs),
                                key: ValueKey('monitoring-rank-time-$key'),
                                maxLines: 1,
                                style: _figures(
                                  uiText(
                                    size: 13.5,
                                    weight: FontWeight.w600,
                                    color: p.ink,
                                  ),
                                ),
                              ),
                            ],
                          ),
                          const SizedBox(height: 6),
                          ClipRRect(
                            borderRadius: BorderRadius.circular(4),
                            child: SizedBox(
                              height: 8,
                              child: Stack(
                                fit: StackFit.expand,
                                children: [
                                  ColoredBox(color: p.quiet),
                                  FractionallySizedBox(
                                    alignment: Alignment.centerLeft,
                                    widthFactor: share,
                                    child: ColoredBox(color: p.blue),
                                  ),
                                ],
                              ),
                            ),
                          ),
                          const SizedBox(height: 5),
                          Text(
                            note,
                            maxLines: 1,
                            overflow: TextOverflow.ellipsis,
                            style: _figures(uiText(size: 12.5, color: p.muted)),
                          ),
                        ],
                      ),
                    ),
                    const SizedBox(width: 6),
                    AnimatedRotation(
                      turns: open ? .5 : 0,
                      duration: const Duration(milliseconds: 150),
                      child: Icon(
                        Icons.expand_more_rounded,
                        size: 20,
                        color: p.muted,
                      ),
                    ),
                  ],
                ),
              ),
            ),
          ),
          if (open) _rankDetail(p, row, days),
        ],
      ),
    );
  }

  Widget _rankDetail(AppPalette p, UsageRank row, List<String> days) {
    Widget fact(String label, String value) => Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      mainAxisSize: MainAxisSize.min,
      children: [
        Text(label, maxLines: 1, style: AppField.labelStyle(p)),
        Text(
          value,
          maxLines: 1,
          style: _figures(
            uiText(size: 13, weight: FontWeight.w600, color: p.ink),
          ),
        ),
      ],
    );
    final top = row.daily.fold<int>(0, math.max);
    final shareTop = row.users.fold<int>(
      0,
      (m, user) => math.max(m, user.connectedMs),
    );
    return Padding(
      key: ValueKey('monitoring-detail-${row.key ?? ''}'),
      padding: const EdgeInsets.fromLTRB(12, 4, 12, 14),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        mainAxisSize: MainAxisSize.min,
        children: [
          Wrap(
            spacing: 24,
            runSpacing: 8,
            children: [
              if (days.length > 1)
                fact(
                  l10n.usageDaysConnected,
                  l10n.usageDaysOf(row.daysUsed, days.length),
                ),
              if (row.firstAt != null)
                fact(l10n.usageFirst, usageDateTime(row.firstAt!)),
              if (row.lastAt != null)
                fact(l10n.usageLast, usageDateTime(row.lastAt!)),
            ],
          ),
          if (days.length > 1) ...[
            const SizedBox(height: 12),
            Text(l10n.usageByDay, style: AppField.labelStyle(p)),
            const SizedBox(height: 6),
            SizedBox(
              height: 84,
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.end,
                children: [
                  for (final (index, day) in days.indexed)
                    Expanded(
                      child: Tooltip(
                        message: l10n.usageDayBar(
                          usageDayLabel(day),
                          usageDuration(row.daily[index]),
                          row.dailyConnections[index],
                        ),
                        child: Padding(
                          padding: EdgeInsets.symmetric(
                            horizontal: days.length > 14 ? 1 : 3,
                          ),
                          child: Align(
                            alignment: Alignment.bottomCenter,
                            child: FractionallySizedBox(
                              heightFactor: top <= 0 || row.daily[index] <= 0
                                  ? .025
                                  : math.max(.05, row.daily[index] / top),
                              child: ConstrainedBox(
                                constraints: const BoxConstraints(maxWidth: 28),
                                child: DecoratedBox(
                                  decoration: BoxDecoration(
                                    color: row.daily[index] > 0
                                        ? p.blue
                                        : p.quiet,
                                    borderRadius: const BorderRadius.vertical(
                                      top: Radius.circular(3),
                                    ),
                                  ),
                                  child: const SizedBox.expand(),
                                ),
                              ),
                            ),
                          ),
                        ),
                      ),
                    ),
                ],
              ),
            ),
            const SizedBox(height: 4),
            Row(
              children: [
                Text(
                  usageDayLabel(days.first),
                  style: _figures(uiText(size: 11.5, color: p.faintText)),
                ),
                const Spacer(),
                Text(
                  usageDayLabel(days.last),
                  style: _figures(uiText(size: 11.5, color: p.faintText)),
                ),
              ],
            ),
          ],
          if (row.users.isNotEmpty) ...[
            const SizedBox(height: 12),
            Text(l10n.usageWhoUsed, style: AppField.labelStyle(p)),
            const SizedBox(height: 4),
            for (final user in row.users.take(12))
              Padding(
                padding: const EdgeInsets.only(top: 4),
                child: Row(
                  children: [
                    Expanded(
                      flex: 4,
                      child: Text(
                        user.account ?? l10n.usageUnknownAccount,
                        maxLines: 1,
                        overflow: TextOverflow.ellipsis,
                        style: uiText(size: 13, color: p.ink2),
                      ),
                    ),
                    const SizedBox(width: 8),
                    Expanded(
                      flex: 5,
                      child: ClipRRect(
                        borderRadius: BorderRadius.circular(3),
                        child: SizedBox(
                          height: 6,
                          child: Stack(
                            fit: StackFit.expand,
                            children: [
                              ColoredBox(color: p.quiet),
                              FractionallySizedBox(
                                alignment: Alignment.centerLeft,
                                widthFactor: shareTop <= 0
                                    ? 0
                                    : (user.connectedMs / shareTop).clamp(0.0, 1.0),
                                child: ColoredBox(color: p.blue),
                              ),
                            ],
                          ),
                        ),
                      ),
                    ),
                    const SizedBox(width: 8),
                    ConstrainedBox(
                      constraints: const BoxConstraints(minWidth: 84),
                      child: Text(
                        usageDuration(user.connectedMs),
                        maxLines: 1,
                        textAlign: TextAlign.right,
                        style: _figures(
                          uiText(
                            size: 12.5,
                            weight: FontWeight.w600,
                            color: p.ink2,
                          ),
                        ),
                      ),
                    ),
                  ],
                ),
              ),
          ],
        ],
      ),
    );
  }
}
