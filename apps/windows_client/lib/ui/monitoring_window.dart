import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/material.dart';

import '../data/desktop_previews.dart';
import '../data/server_clock.dart';
import '../data/usage_monitor.dart';
import '../l10n/l10n.dart';
import '../models/desktop_machine.dart';
import 'account_menu.dart' show AccountMonogram;
import 'app_dialog.dart';
import 'app_form.dart';
import 'app_theme.dart';
import 'korean_text.dart';
import 'monitoring_charts.dart';
import 'monitoring_motion.dart';

/// 모니터링 inside the app, for an administrator (the owner, 2026-12-29;
/// "더 개쩔게", 2026-12-30): 지금 (who is signed in, and every desktop somebody
/// is connected to with its screen, how long and how its picture runs), 내역
/// (one day's sign-ins and connections as a list with a search, or as a
/// timeline with a line per person) and 통계 (connected time against the
/// period before, day by day, by hour of the week, per person and per
/// desktop). It only reads (lib/data/usage_monitor.dart).
///
/// [previews] and [machines]: the launcher's source of desktop pictures and
/// its list of desktops. With both, a connection's card shows the screen an
/// administrator's launcher shows too, by the same rules (the picture stays
/// in memory, and goes when the desktop's Windows session changes); without
/// them, or where pictures are turned off, the cards have no picture.
///
/// A window on a PC; the whole screen on a phone or in a small window.
/// 크게 보기 lets the window take the whole of the app's own ("아쉬운것 다
/// 해보삼", 2026-12-30): where that is wide, 지금 is laid out as a board with
/// the people and what happened today beside the desktops. [large] says how
/// it opens; without it, as it was left the last time while the app ran.
/// [current] says whether the sign-in it was opened by is still the app's:
/// once it is not, the window closes by itself, so nothing of it stays on a
/// screen that was signed out.
Future<void> showMonitoring(
  BuildContext context, {
  required UsageBrokerApi api,
  required String token,
  String? self,
  bool Function()? current,
  DesktopPreviewSource? previews,
  Iterable<DesktopMachine> Function()? machines,
  DateTime Function() clock = serverNow,
  Duration Function()? elapsed,
  bool? large,
}) => showDialog<void>(
  context: context,
  builder: (_) => MonitoringWindow(
    api: api,
    token: token,
    self: self,
    current: current,
    previews: previews,
    machines: machines,
    clock: clock,
    elapsed: elapsed,
    large: large,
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
    this.previews,
    this.machines,
    this.clock = serverNow,
    this.elapsed,
    this.large,
    this.liveInterval = const Duration(seconds: 5),
  });
  final UsageBrokerApi api;
  final String token;

  /// The login id of whoever looks: marked 나 in 지금.
  final String? self;
  final bool Function()? current;

  /// The launcher's desktop pictures and its desktops (see [showMonitoring]).
  final DesktopPreviewSource? previews;
  final Iterable<DesktopMachine> Function()? machines;
  final DateTime Function() clock;

  /// A steady count of time, as a stopwatch gives it (the window's own where
  /// none is given): lengths that run by the second are measured by it.
  /// [clock] is no such count: it is set anew by the server's answers.
  final Duration Function()? elapsed;

  /// 크게 보기 when it opens; null: as it was left the last time.
  final bool? large;
  final Duration liveInterval;

  /// How the window was left the last time, while the app runs.
  static bool _largeLast = false;

  @visibleForTesting
  static set largeLast(bool value) => _largeLast = value;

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

  /// 내역 as a timeline instead of a list, and the mark that was touched.
  bool _timelineView = false;
  int? _mark;

  /// Counts the answers of 지금: the dots beside what is live beat with it.
  int _beat = 0;
  UsageLive? _lastLive;

  /// Today's counts as the last answer had them: a change is somebody who
  /// came or went.
  String? _todayMarks;

  /// When the last answer of 지금 came here, by the steady count.
  Duration? _liveSeen;
  final Stopwatch _stopwatch = Stopwatch()..start();

  Duration _steady() => widget.elapsed?.call() ?? _stopwatch.elapsed;

  /// The route this window is, and the routes it opened above itself (the
  /// date picker, a menu): they go with it.
  Route<dynamic>? _route;
  final Set<Route<dynamic>> _above = {};

  /// What a route of this window shows, so the window knows that route.
  Widget _mine(Widget child) => Builder(
    builder: (context) {
      final route = ModalRoute.of(context);
      if (route != null && !identical(route, _route) && !_above.contains(route)) {
        _above
          ..removeWhere((known) => !known.isActive)
          ..add(route);
      }
      return child;
    },
  );

  /// 크게 보기: the window takes the whole of the app's own.
  late bool _large = widget.large ?? MonitoringWindow._largeLast;

  /// 지금 as a board (set while it is laid out): 크게 보기 in a wide window.
  bool _board2 = false;

  /// What came on screen since the tab was chosen: each part comes in once
  /// ([_enter]), not again when it is built anew.
  final Set<String> _entered = {};

  /// A part that comes in once, [order] steps after the first of its list.
  /// Whether [list] is being built for the first time since its tab was
  /// opened: its rows come in with it. A row built later (scrolled to, or
  /// new in a later answer) is simply there.
  bool _opens(String list) {
    if (_entered.add('list-$list')) {
      _opening.add(list);
      WidgetsBinding.instance.addPostFrameCallback(
        (_) => _opening.remove(list),
      );
    }
    return _opening.contains(list);
  }

  final Set<String> _opening = {};

  Widget _enter(String id, int order, Widget child, {double rise = 10}) =>
      UsageEnter(
        key: ValueKey('enter-$id'),
        play: _entered.add(id),
        delay: UsageEnter.stagger(order),
        rise: rise,
        child: child,
      );

  /// What each desktop's Host said of its picture's rate (kbps), answer by
  /// answer, while the window looked: the newest last. A card draws the
  /// last minutes from it.
  final Map<String, List<int>> _rates = {};
  static const _rateSamples = 36;

  /// What happened today, the newest first: worked out once for an answer.
  UsageTimeline? _feedOf;
  Set<String> _feedSeen = const {};
  List<_FeedItem> _feed = const [];

  /// The launcher's desktops by id, looked up once for a frame.
  Map<String, DesktopMachine>? _machines;

  /// The pictures of the desktops somebody is connected to (desktop-preview-v1,
  /// as on the launcher): asked while 지금 is on screen, every half minute.
  DesktopPreviewBoard? _board;
  bool _onScreen = true;
  Set<String> _wallIds = const {};

  DesktopMachine? _machine(String desktopId) =>
      (_machines ??= {
        for (final machine in widget.machines?.call() ?? const <DesktopMachine>[])
          machine.id: machine,
      })[desktopId];

  /// The desktops of the cards, as the launcher lists them.
  List<DesktopMachine> _wallMachines() {
    final ids = _wallIds;
    return [
      for (final machine in widget.machines?.call() ?? const <DesktopMachine>[])
        if (ids.contains(machine.id)) machine,
    ];
  }

  bool get _picturesWanted => _onScreen && _tab == MonitoringTab.now;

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
    final previews = widget.previews;
    if (previews != null && widget.machines != null) {
      _board = DesktopPreviewBoard(
        changed: () {
          if (mounted) setState(() {});
        },
        clock: widget.clock,
      )..start(previews, machines: _wallMachines, visible: () => _picturesWanted);
    }
    WidgetsBinding.instance.addObserver(this);
    // The sign-in this was opened by: looked at every second, because a
    // screen that was signed out must not keep showing it. Lengths that run
    // ("12분") follow the clock twice a minute.
    _watch = Timer.periodic(const Duration(seconds: 1), (_) {
      if (!mounted) return;
      if (widget.current?.call() == false) {
        _close();
        return;
      }
      _ticks++;
      // A Host takes a new picture every 30 seconds at most: the cards ask
      // that often while 지금 is on screen (the board itself asks once a
      // minute, as on the first screen).
      if (_ticks % 30 == 0 && _picturesWanted) unawaited(_board?.poll());
      // The cards of 지금 count the seconds.
      final running =
          _tab == MonitoringTab.now &&
          (_monitor.live.value?.connections.isNotEmpty ?? false);
      if (running || _ticks % 30 == 0) setState(() {});
    });
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    _onScreen =
        state == AppLifecycleState.resumed ||
        state == AppLifecycleState.inactive;
    _monitor.active = _onScreen;
    if (_picturesWanted) unawaited(_board?.poll());
  }

  void _changed() {
    if (!mounted) return;
    // The sign-in ended: the app says so itself; this window just goes.
    if (_monitor.live.failure == UsageFailure.signedOut) {
      _close();
      return;
    }
    final live = _monitor.live.value;
    if (!identical(live, _lastLive)) {
      _lastLive = live;
      _liveSeen = _steady();
      _beat++;
      // The cards changed: a desktop that is new among them is asked for its
      // picture at once, one that left loses it.
      final ids = {for (final c in live?.connections ?? const <UsageConnection>[]) c.desktopId};
      if (ids.length != _wallIds.length || !ids.containsAll(_wallIds)) {
        _wallIds = ids;
        _board?.listed(_wallMachines(), ask: _picturesWanted);
      }
      _rates.removeWhere((id, _) => !ids.contains(id));
      // A desktop or a person that left comes in again when it comes back.
      final names = {
        for (final person in live?.persons ?? const <UsagePerson>[])
          'person-${person.account ?? ''}',
      };
      _entered.removeWhere(
        (id) =>
            id.startsWith('card-') && !ids.contains(id.substring(5)) ||
            id.startsWith('person-') && !names.contains(id),
      );
      for (final c in live?.connections ?? const <UsageConnection>[]) {
        final kbps = c.kbps;
        if (kbps == null) continue;
        final line = _rates.putIfAbsent(c.desktopId, () => []);
        line.add(kbps);
        if (line.length > _rateSamples) line.removeAt(0);
      }
      // Somebody came or went: today's line and what happened today are
      // read now, not at their next half minute.
      final marks = live == null
          ? null
          : '${live.todayLogins}/${live.todayConnections}/${live.logins.length}/${live.connections.length}';
      if (marks != _todayMarks) {
        final first = _todayMarks == null;
        _todayMarks = marks;
        if (!first && marks != null && _tab == MonitoringTab.now) {
          unawaited(_monitor.readPulse());
        }
      }
    }
    setState(() {});
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    _route = ModalRoute.of(context);
  }

  /// The sign-in ended: this window goes, with what it opened above itself.
  /// Its own routes are taken away, not whatever is on top: that may be a
  /// date picker of this window (the window would stay behind it), or the
  /// app's own word about the sign-in (which must stay).
  void _close() {
    if (_closing || !mounted) return;
    _closing = true;
    for (final route in _above.toList()) {
      if (route.isActive) route.navigator?.removeRoute(route);
    }
    _above.clear();
    final route = _route;
    if (route != null && route.isActive && !route.isFirst) {
      route.navigator?.removeRoute(route);
    } else {
      Navigator.of(context).maybePop();
    }
  }

  @override
  void dispose() {
    _watch?.cancel();
    _board?.stop();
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
    _entered.clear();
    setState(() => _tab = tab);
    _monitor
      ..watchNow = tab == MonitoringTab.now
      ..watchHistory = tab == MonitoringTab.history
      ..watchTimeline = tab == MonitoringTab.history && _timelineView
      ..watchStats = tab == MonitoringTab.stats;
    if (tab == MonitoringTab.now) unawaited(_board?.poll());
    if (tab == MonitoringTab.history && _monitor.history.value == null) {
      unawaited(_monitor.readHistory());
    }
    if (tab == MonitoringTab.history &&
        _timelineView &&
        _monitor.timeline.value == null) {
      unawaited(_monitor.readTimeline());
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
    _machines = null;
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
        // (A server without today's line has nothing for the third part.)
        _board2 =
            _large &&
            !full &&
            !_tight &&
            _monitor.rich &&
            (box.maxWidth - side * 2) / scale >= 1120;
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
    final still = MediaQuery.disableAnimationsOf(context);
    final change = still ? Duration.zero : const Duration(milliseconds: 260);
    // 크게 보기: the whole of the app's window, edge to edge. The window
    // grows to it and back (its sides, its corners, its room).
    return Dialog(
      key: const Key('monitoring-window'),
      backgroundColor: p.tile,
      surfaceTintColor: Colors.transparent,
      insetPadding: _large ? EdgeInsets.zero : const EdgeInsets.all(24),
      insetAnimationDuration: change,
      insetAnimationCurve: Curves.easeOutCubic,
      clipBehavior: Clip.antiAlias,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.circular(_large ? 0 : 18),
        side: BorderSide(color: _large ? Colors.transparent : p.tileLine),
      ),
      child: AnimatedContainer(
        duration: change,
        curve: Curves.easeOutCubic,
        constraints: _large
            ? BoxConstraints(maxWidth: size.width, maxHeight: size.height)
            : BoxConstraints(maxWidth: 1040 * grow, maxHeight: 780 * grow),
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
          // A phone or a small window is the whole screen already.
          if (!full)
            IconButton(
              key: const Key('monitoring-large'),
              tooltip: _large ? l10n.usageSmaller : l10n.usageLarger,
              onPressed: () => setState(() {
                _large = !_large;
                MonitoringWindow._largeLast = _large;
              }),
              style: quiet(),
              icon: Icon(
                _large
                    ? Icons.close_fullscreen_rounded
                    : Icons.open_in_full_rounded,
                size: 18,
              ),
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
    final tiles = <(String, String, int?, IconData, String Function(int))>[
      (
        'people',
        l10n.usageSignedInNow,
        live?.people,
        Icons.person_outline_rounded,
        (value) => l10n.usagePeople(value),
      ),
      (
        'connected',
        l10n.usageConnectedNow,
        live?.connections.length,
        Icons.desktop_windows_outlined,
        (value) => l10n.usageOpen(value),
      ),
      (
        'logins',
        l10n.usageSignInsToday,
        live?.todayLogins,
        Icons.login_rounded,
        (value) => l10n.usageTimes(value),
      ),
      (
        'connections',
        l10n.usageConnectionsToday,
        live?.todayConnections,
        Icons.link_rounded,
        (value) => l10n.usageTimes(value),
      ),
    ];
    Widget tile((String, String, int?, IconData, String Function(int)) item) => Container(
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
          UsageCountText(
            textKey: Key('monitoring-value-${item.$1}'),
            value: item.$3,
            format: item.$5,
            style: uiText(
              size: 20,
              weight: FontWeight.w700,
              color: p.ink,
              height: 1.3,
            ),
          ),
        ],
      ),
    );
    return LayoutBuilder(
      builder: (context, box) {
        final scale = MediaQuery.textScalerOf(context).scale(1);
        Widget row(
          List<(String, String, int?, IconData, String Function(int))> items,
        ) => Row(
          children: [
            for (final (index, item) in items.indexed) ...[
              if (index > 0) const SizedBox(width: 8),
              Expanded(
                child: _enter('tile-${item.$1}', tiles.indexOf(item), tile(item), rise: 6),
              ),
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
  /// another time zone. [week]: with the table of weekdays and hours, which
  /// the server counts by its own clock too (every other time of day in the
  /// window, the hours along a day's charts with them, is this device's).
  String? _zoneNote({bool week = false}) {
    final live = _monitor.live.value;
    if (live == null) return null;
    if (widget.clock().timeZoneOffset.inMinutes == live.utcOffsetMinutes) {
      return null;
    }
    final offset = live.utcOffsetMinutes;
    final zone =
        live.timeZone ??
        'UTC${offset < 0 ? '-' : '+'}${_two(offset.abs() ~/ 60)}:${_two(offset.abs() % 60)}';
    return week ? l10n.usageZoneNoteWeek(zone) : l10n.usageZoneNote(zone);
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
    // The server's clock by its own word: what it said when it answered, and
    // how long ago that came here. This device's clock only measures that
    // length, so lengths that run by the second do not carry its error.
    final seen = _liveSeen;
    final now = live == null || seen == null
        ? widget.clock()
        : live.checkedAt.add(_steady() - seen);
    if (live == null) {
      return _page([
        _strip(p),
        const SizedBox(height: 12),
        _fill(
          _state(
            p,
            failure: read.failure,
            onRetry: () => unawaited(_monitor.readLive()),
          ),
        ),
      ]);
    }
    final persons = live.persons, connections = live.connections;
    final board = _board2;
    final quiet = connections.isEmpty && _monitor.rich;
    final nobody = _enter(
      'wall-empty',
      2,
      _quietWell(
        p,
        Icons.desktop_windows_outlined,
        l10n.usageNoDesktopInUse,
        key: const Key('monitoring-wall-empty'),
      ),
    );
    // The desktops: today's line, then a card for each that is in use.
    final desks = <Widget>[
      if (_monitor.rich) ...[
        _enter('pulse', 1, _pulse(p)),
        // "오늘" is the server's day.
        if (_zoneNote() case final zone?)
          _note(p, zone, key: const Key('monitoring-zone-note')),
        const SizedBox(height: 14),
      ],
      if (connections.isNotEmpty) ...[
        _section(p, l10n.usageInUse, connections.length),
        const SizedBox(height: 8),
        _wall(p, connections, now),
        const SizedBox(height: 16),
      ] else if (_monitor.rich) ...[
        // Nobody is connected: the cards' place says so, and nothing jumps
        // when the first one comes.
        _section(p, l10n.usageInUse, 0),
        const SizedBox(height: 8),
        if (!board) ...[nobody, const SizedBox(height: 16)],
      ],
    ];
    final people = <Widget>[
      if (persons.isEmpty) ...[
        _section(p, l10n.usagePeopleSection, 0),
        const SizedBox(height: 8),
        _enter(
          'people-empty',
          3,
          _quietWell(
            p,
            Icons.person_outline_rounded,
            l10n.usageNobodySignedIn,
            key: const Key('monitoring-empty'),
          ),
        ),
      ] else ...[
        _section(p, l10n.usagePeopleSection, persons.length),
        for (final (index, person) in persons.indexed)
          Padding(
            padding: const EdgeInsets.only(top: 8),
            child: _enter(
              'person-${person.account ?? ''}',
              3 + index,
              _person(p, person, now, wide && !board),
            ),
          ),
        _note(p, l10n.usageStaysNote, key: const Key('monitoring-now-note')),
      ],
    ];
    if (board) {
      // 크게 보기 in a wide window: the desktops at the left, the people and
      // what happened today beside them, all of it on screen at once.
      final side = (MediaQuery.sizeOf(context).width * .27).clamp(330.0, 440.0);
      return Row(
        key: const Key('monitoring-board'),
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _strip(p),
                const SizedBox(height: 12),
                Expanded(
                  child: quiet
                      // Nobody is connected: the cards' place is as large as
                      // the cards would be, down to the window's foot.
                      ? CustomScrollView(
                          key: const Key('monitoring-now'),
                          slivers: [
                            SliverList.list(children: desks),
                            SliverFillRemaining(
                              hasScrollBody: false,
                              child: nobody,
                            ),
                          ],
                        )
                      : ListView(
                          key: const Key('monitoring-now'),
                          children: desks,
                        ),
                ),
              ],
            ),
          ),
          const SizedBox(width: 16),
          SizedBox(
            width: side,
            child: LayoutBuilder(
              builder: (context, box) => Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  // The people take the room they need, to 5 parts of 11;
                  // what happened today has the rest.
                  ConstrainedBox(
                    constraints: BoxConstraints(
                      maxHeight: math.max(0, (box.maxHeight - 12) * 5 / 11),
                    ),
                    child: ListView(
                      key: const Key('monitoring-now-people'),
                      shrinkWrap: true,
                      children: people,
                    ),
                  ),
                  const SizedBox(height: 12),
                  Expanded(child: _feedPanel(p)),
                ],
              ),
            ),
          ),
        ],
      );
    }
    final parts = [...desks, ...people];
    return _page([
      _strip(p),
      const SizedBox(height: 12),
      _fill(
        _tight
            ? Column(
                key: const Key('monitoring-now'),
                crossAxisAlignment: CrossAxisAlignment.stretch,
                mainAxisSize: MainAxisSize.min,
                children: parts,
              )
            : ListView(key: const Key('monitoring-now'), children: parts),
      ),
    ]);
  }

  /// A part that holds nothing right now says so in its own room.
  Widget _quietWell(AppPalette p, IconData icon, String text, {Key? key}) =>
      Semantics(
        container: true,
        child: _well(
          p,
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 22),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              mainAxisAlignment: MainAxisAlignment.center,
              children: [
                Icon(icon, size: 26, color: p.disabled),
                const SizedBox(height: 8),
                KeepAllText(
                  text,
                  key: key,
                  textAlign: TextAlign.center,
                  style: uiText(size: 13, color: p.muted, height: 1.5),
                ),
              ],
            ),
          ),
        ),
      );

  /// What happened today, the newest first: every sign-in and connection
  /// that began or ended, from today's timeline (the one 지금's chart reads).
  List<_FeedItem> _feedItems(UsageTimeline? line) {
    if (line == null) return const [];
    if (identical(line, _feedOf)) return _feed;
    final limit = line.until;
    bool today(DateTime time) =>
        !time.isBefore(line.start) && !time.isAfter(limit);
    final items = <_FeedItem>[];
    for (final span in line.spans) {
      if (today(span.startedAt)) items.add(_FeedItem(span, true));
      final end = span.endedAt;
      if (!span.live && end != null && today(end)) {
        items.add(_FeedItem(span, false));
      }
    }
    items.sort((a, b) {
      final time = b.time.compareTo(a.time);
      return time != 0 ? time : a.id.compareTo(b.id);
    });
    _feedOf = line;
    // What the list before this one held: the rest is new.
    _feedSeen = {for (final item in _feed) item.id};
    return _feed = items.length > _FeedItem.most
        ? items.sublist(0, _FeedItem.most)
        : items;
  }

  /// One thing that happened: when, who, and what in a few words.
  Widget _feedRow(AppPalette p, _FeedItem item, int index) {
    final span = item.span;
    final login = span.kind == UsageEventKind.login;
    final name = span.account ?? l10n.usageUnknownAccount;
    final desktop = span.desktopName ?? span.desktopId ?? '—';
    final end = span.endedAt;
    final String what;
    if (!login) {
      what = item.begin || end == null
          ? l10n.usageFeedConnected(desktop)
          : l10n.usageFeedLeft(
              desktop,
              usageDuration(end.difference(span.startedAt).inMilliseconds),
            );
    } else if (item.begin) {
      what = [
        l10n.usageKindLogin,
        if (span.platform != UsagePlatform.unknown)
          usageClient(span.platform, null),
      ].join(' · ');
    } else {
      what = switch (span.endReason) {
        null => l10n.usageFeedSignInEnded,
        'logout' => l10n.usageEndLogout,
        'session_idle_timeout' => l10n.usageEndIdle,
        _ => '${l10n.usageFeedSignInEnded} · ${usageEndReason(span.event)}',
      };
    }
    final tone = !item.begin
        ? p.faintText
        : login
        ? p.muted
        : p.green;
    final icon = login
        ? (item.begin ? Icons.login_rounded : Icons.logout_rounded)
        : (item.begin
              ? Icons.desktop_windows_outlined
              : Icons.desktop_access_disabled_outlined);
    return Semantics(
      container: true,
      child: Container(
        key: ValueKey('monitoring-feed-${item.id}'),
        padding: const EdgeInsets.fromLTRB(12, 7, 12, 7),
        decoration: BoxDecoration(
          border: index == 0
              ? null
              : Border(top: BorderSide(color: p.tileLine)),
        ),
        child: Row(
          children: [
            Text(
              usageClock(item.time),
              maxLines: 1,
              style: _figures(uiText(size: 12, color: p.faintText)),
            ),
            const SizedBox(width: 10),
            Container(
              width: 26,
              height: 26,
              alignment: Alignment.center,
              decoration: BoxDecoration(
                color: tone.withValues(alpha: p.dark ? .16 : .11),
                borderRadius: BorderRadius.circular(8),
              ),
              child: Icon(icon, size: 15, color: tone),
            ),
            const SizedBox(width: 10),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                mainAxisSize: MainAxisSize.min,
                children: [
                  Text(
                    name,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: uiText(
                      size: 13,
                      weight: FontWeight.w600,
                      color: item.begin ? p.ink : p.ink2,
                    ),
                  ),
                  Text(
                    what,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: _figures(uiText(size: 12.5, color: p.muted)),
                  ),
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }

  /// 오늘 있었던 일, beside the desktops of the board.
  Widget _feedPanel(AppPalette p) {
    final read = _monitor.pulse;
    final items = _feedItems(read.value);
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _section(p, l10n.usageFeedTitle),
        const SizedBox(height: 8),
        Expanded(
          child: _well(
            p,
            child: read.value == null
                ? _state(p, failure: read.failure)
                : items.isEmpty
                ? _state(
                    p,
                    text: l10n.usageFeedEmpty,
                    key: const Key('monitoring-feed-empty'),
                  )
                : ListView.builder(
                    key: const Key('monitoring-feed'),
                    itemCount: items.length,
                    itemBuilder: (context, index) {
                      // With the list: one after another. Later: only what
                      // is new at its head comes in, at once.
                      final opening = _opens('feed');
                      return UsageEnter(
                        key: ValueKey('enter-feed-${items[index].id}'),
                        play: opening
                            ? index < 14
                            : index < 2 && !_feedSeen.contains(items[index].id),
                        delay: opening
                            ? UsageEnter.stagger(index)
                            : Duration.zero,
                        rise: 8,
                        child: _feedRow(p, items[index], index),
                      );
                    },
                  ),
          ),
        ),
      ],
    );
  }

  /// A part's name, with how many it holds where that is a number.
  Widget _section(AppPalette p, String title, [int? count]) => Semantics(
    container: true,
    child: Row(
      children: [
        Flexible(
          child: Text(
            title,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: AppField.labelStyle(p),
          ),
        ),
        if (count != null) ...[
          const SizedBox(width: 6),
          Text(
            '$count',
            maxLines: 1,
            style: _figures(
              uiText(size: 12, weight: FontWeight.w600, color: p.faintText),
            ),
          ),
        ],
      ],
    ),
  );

  /// 오늘 동시 연결: how many were connected at once since midnight, and the
  /// most of them.
  Widget _pulse(AppPalette p) {
    final line = _monitor.pulse.value;
    final scaler = MediaQuery.textScalerOf(context);
    final span = line == null
        ? 1
        : math.max(1, line.end.difference(line.start).inMilliseconds);
    final (most, at) = line?.most ?? (0, null);
    final peak = line == null
        ? ''
        : most == 0 || at == null
        ? l10n.usageNoneYet
        : l10n.usagePeakAt(most, usageClock(at));
    return Semantics(
      container: true,
      child: _well(
        p,
        child: Padding(
          key: const Key('monitoring-pulse'),
          padding: const EdgeInsets.fromLTRB(12, 9, 12, 8),
          child: Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            mainAxisSize: MainAxisSize.min,
            children: [
              Row(
                children: [
                  Expanded(
                    child: Text(
                      l10n.usageAtOnceToday,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: AppField.labelStyle(p),
                    ),
                  ),
                  const SizedBox(width: 8),
                  Text(
                    peak,
                    key: const Key('monitoring-pulse-peak'),
                    maxLines: 1,
                    style: _figures(
                      uiText(size: 12.5, weight: FontWeight.w600, color: p.ink2),
                    ),
                  ),
                ],
              ),
              const SizedBox(height: 4),
              if (line == null)
                // The room the chart takes, so nothing jumps when it comes.
                SizedBox(height: (_board2 ? 96 : 64) + scaler.scale(11) + 6)
              else
                UsageAtOnce(
                  height: _board2 ? 96 : 64,
                  steps: [
                    for (final (time, count) in line.atOnce)
                      (
                        time.difference(line.start).inMilliseconds / span,
                        count,
                      ),
                  ],
                  until: line.until.difference(line.start).inMilliseconds / span,
                  running: true,
                  hours: usageDayHours(line.start, line.end),
                  surface: p.tileWell,
                  tip: (where, count) => l10n.usageAtOnceAt(
                    usageClock(
                      line.start.add(
                        Duration(milliseconds: (span * where).round()),
                      ),
                    ),
                    count,
                  ),
                ),
            ],
          ),
        ),
      ),
    );
  }

  /// The desktops somebody is connected to, as cards side by side. Few of
  /// them share the row between them, so a quiet hour does not leave most of
  /// it bare: one alone lies across it with its screen large, two take half
  /// each.
  Widget _wall(AppPalette p, List<UsageConnection> connections, DateTime now) =>
      LayoutBuilder(
        key: const Key('monitoring-wall'),
        builder: (context, box) {
          final scale = MediaQuery.textScalerOf(context).scale(1);
          final width = box.maxWidth / scale;
          final most = ((width + 10) ~/ 270).clamp(1, _large ? 6 : 4);
          Widget card(int index, {double? screen}) => _enter(
            'card-${connections[index].desktopId}',
            2 + index,
            _connection(
              p,
              connections[index],
              now,
              screen: screen,
              room: box.maxWidth,
            ),
          );
          if (connections.length == 1 && _board != null && width >= 560) {
            return card(0, screen: (box.maxWidth * .46).clamp(260.0, 520.0));
          }
          final columns = math.min(
            most,
            math.max(connections.length, math.min(most, 2)),
          );
          return Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              for (var at = 0; at < connections.length; at += columns) ...[
                if (at > 0) const SizedBox(height: 10),
                // The cards of a row end together, whatever each has to say.
                IntrinsicHeight(
                  child: Row(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      for (var i = at; i < at + columns; i++) ...[
                        if (i > at) const SizedBox(width: 10),
                        Expanded(
                          child: i < connections.length
                              ? card(i)
                              : const SizedBox(),
                        ),
                      ],
                    ],
                  ),
                ),
              ],
            ],
          );
        },
      );

  /// "1:05:09": a length that runs, to the second.
  String _running(DateTime? since, DateTime now) {
    if (since == null) return '—';
    final seconds = math.max(0, now.difference(since).inSeconds);
    return '${seconds ~/ 3600}:${_two(seconds % 3600 ~/ 60)}:${_two(seconds % 60)}';
  }

  /// "2560×1440 · 60fps · 8.4Mbps": the picture as the desktop's Host says
  /// it right now. Null where it says nothing.
  String? _picture(UsageConnection connection) {
    final screens = connection.screens;
    final parts = [
      if (screens.length == 1)
        '${screens.single.width}×${screens.single.height}'
      else if (screens.length > 1)
        l10n.usageScreens(screens.length),
      if (connection.fps case final fps?) '${fps.round()}fps',
      if (connection.kbps case final kbps?)
        kbps >= 1000
            ? '${(kbps / 1000).toStringAsFixed(1)}Mbps'
            : '${kbps}kbps',
    ];
    return parts.isEmpty ? null : parts.join(' · ');
  }

  /// One connection: the desktop's screen as its Host shows it to an
  /// administrator (where pictures are on), who is on it from which app and
  /// address, since when, for how long, and how the picture runs (with the
  /// rate of the last minutes as a small line, as far as the window saw it).
  /// [screen]: the only card of a wide row, with the screen that wide at
  /// its left and the rest beside it.
  Widget _connection(
    AppPalette p,
    UsageConnection connection,
    DateTime now, {
    double? screen,
    double room = 0,
  }) {
    final machine = _machine(connection.desktopId);
    final preview = machine == null ? null : _board?.current(machine);
    final picture = preview?.picture;
    final note = desktopPreviewNote(preview?.state);
    final name = connection.account ?? l10n.usageUnknownAccount;
    final self = connection.account != null && connection.account == widget.self;
    final figures = _picture(connection);
    final since = connection.since;
    final wide = screen != null;
    const overInk = Color(0xFFF1F4F6);
    Widget over(List<Widget> children) => Container(
      padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 2),
      decoration: BoxDecoration(
        color: const Color(0xC40B0E10),
        borderRadius: BorderRadius.circular(999),
      ),
      child: Row(mainAxisSize: MainAxisSize.min, children: children),
    );
    final state = over([
      UsageLiveDot(
        color: connection.ready
            ? const Color(0xFF62E3A9)
            : const Color(0xFF9AADB6),
        beat: _beat,
      ),
      const SizedBox(width: 1),
      Text(
        connection.ready ? l10n.usageStateConnected : l10n.usagePreparing,
        maxLines: 1,
        style: uiText(size: 11.5, weight: FontWeight.w600, color: overInk),
      ),
    ]);
    // The length runs by the second, for the eye. A name that changes every
    // second would keep a screen reader from ever finishing the card; "since
    // 09:12" below says the same to it.
    Widget running(TextStyle style) => ExcludeSemantics(
      child: Text(
        _running(since, now),
        key: ValueKey('monitoring-running-${connection.desktopId}'),
        maxLines: 1,
        style: _figures(style),
      ),
    );
    final chips = Row(
      children: [
        state,
        if (!wide) ...[
          const Spacer(),
          const SizedBox(width: 8),
          over([
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 2.5),
              child: running(
                uiText(size: 11.5, weight: FontWeight.w600, color: overInk),
              ),
            ),
          ]),
        ],
      ],
    );
    final quiet = _figures(uiText(size: 12.5, color: p.muted));
    // The rate of the picture over the last minutes, answer by answer.
    final rates = _rates[connection.desktopId];
    final rate = rates == null || rates.length < 2
        ? null
        : UsageSparkline(
            key: ValueKey('monitoring-rate-${connection.desktopId}'),
            values: List.of(rates),
            size: const Size(64, 18),
          );
    final shown = Stack(
      fit: StackFit.expand,
      children: [
        const ColoredBox(color: AppPalette.stage),
        if (picture != null)
          // A new picture comes over the one before it.
          UsageCrossFade(
            id: picture,
            child: Image(
              key: ValueKey('monitoring-picture-${connection.desktopId}'),
              image: picture.image,
              fit: BoxFit.contain,
              gaplessPlayback: true,
              excludeFromSemantics: true,
              filterQuality: FilterQuality.medium,
              errorBuilder: (_, _, _) => const SizedBox(),
            ),
          )
        else if (note != null)
          Center(
            child: Padding(
              padding: const EdgeInsets.fromLTRB(12, 28, 12, 8),
              child: Text(
                note,
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: uiText(size: 12.5, color: const Color(0xFF9AADB6)),
              ),
            ),
          ),
        Positioned(left: 8, top: 8, right: 8, child: chips),
      ],
    );
    final title = Text(
      connection.desktopName,
      maxLines: 1,
      overflow: TextOverflow.ellipsis,
      style: uiText(size: wide ? 17 : 14.5, weight: FontWeight.w600, color: p.ink),
    );
    final picks = figures == null
        ? null
        : Padding(
            padding: const EdgeInsets.only(top: 1),
            child: Row(
              children: [
                Flexible(
                  child: Text(
                    figures,
                    key: ValueKey('monitoring-figures-${connection.desktopId}'),
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: quiet,
                  ),
                ),
                if (rate != null) ...[const SizedBox(width: 10), rate],
              ],
            ),
          );
    final who = Row(
      children: [
        ExcludeSemantics(
          child: AccountMonogram(label: name, size: wide ? 26 : 22),
        ),
        const SizedBox(width: 8),
        Flexible(
          child: Text(
            name,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: uiText(
              size: wide ? 14.5 : 13.5,
              weight: FontWeight.w600,
              color: p.ink,
            ),
          ),
        ),
        if (self) ...[const SizedBox(width: 6), _me(p)],
      ],
    );
    final from = [
      Text(
        [
          usageClient(connection.platform, connection.version),
          ?connection.address,
        ].join(' · '),
        maxLines: 1,
        overflow: TextOverflow.ellipsis,
        style: quiet,
      ),
      if (since != null)
        Text(
          l10n.usageSince(usageClock(since)),
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: quiet,
        ),
    ];
    if (wide) {
      final clock = running(
        uiText(size: 28, weight: FontWeight.w700, color: p.ink, height: 1.2),
      );
      // What is left beside the picture, by the size of the text.
      final apart =
          (room - screen - 38) / MediaQuery.textScalerOf(context).scale(1) >=
          430;
      return Semantics(
        container: true,
        child: _well(
          p,
          child: IntrinsicHeight(
            key: ValueKey('monitoring-connection-${connection.desktopId}'),
            child: Row(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                SizedBox(
                  width: screen,
                  child: AspectRatio(aspectRatio: 16 / 9, child: shown),
                ),
                Expanded(
                  child: Padding(
                    padding: const EdgeInsets.fromLTRB(18, 12, 18, 12),
                    child: apart
                        // Room for two: what is known of the connection, and
                        // its length at the far side.
                        ? Row(
                            children: [
                              Expanded(
                                child: Column(
                                  mainAxisAlignment: MainAxisAlignment.center,
                                  crossAxisAlignment:
                                      CrossAxisAlignment.stretch,
                                  children: [
                                    title,
                                    ?picks,
                                    const SizedBox(height: 10),
                                    who,
                                    const SizedBox(height: 4),
                                    ...from,
                                  ],
                                ),
                              ),
                              const SizedBox(width: 16),
                              Column(
                                mainAxisAlignment: MainAxisAlignment.center,
                                crossAxisAlignment: CrossAxisAlignment.end,
                                children: [
                                  ExcludeSemantics(
                                    child: Text(
                                      l10n.usageTileTime,
                                      maxLines: 1,
                                      style: AppField.labelStyle(p),
                                    ),
                                  ),
                                  clock,
                                ],
                              ),
                            ],
                          )
                        : Column(
                            mainAxisAlignment: MainAxisAlignment.center,
                            crossAxisAlignment: CrossAxisAlignment.stretch,
                            children: [
                              title,
                              ?picks,
                              const SizedBox(height: 8),
                              clock,
                              const SizedBox(height: 8),
                              who,
                              const SizedBox(height: 4),
                              ...from,
                            ],
                          ),
                  ),
                ),
              ],
            ),
          ),
        ),
      );
    }
    return Semantics(
      container: true,
      child: _well(
        p,
        child: Column(
          key: ValueKey('monitoring-connection-${connection.desktopId}'),
          crossAxisAlignment: CrossAxisAlignment.stretch,
          mainAxisSize: MainAxisSize.min,
          children: [
            if (_board != null)
              // Pictures are on: every card keeps the room of a screen, so
              // the cards stay even and nothing jumps when a picture comes.
              // Without one it says why (locked, the sign-in screen, off).
              AspectRatio(aspectRatio: 16 / 9, child: shown)
            else
              // Pictures are off: a strip for the two marks.
              ColoredBox(
                color: AppPalette.stage,
                child: Padding(padding: const EdgeInsets.all(8), child: chips),
              ),
            Padding(
              padding: const EdgeInsets.fromLTRB(12, 9, 12, 11),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                mainAxisSize: MainAxisSize.min,
                children: [
                  title,
                  ?picks,
                  const SizedBox(height: 9),
                  who,
                  const SizedBox(height: 4),
                  ...from,
                ],
              ),
            ),
          ],
        ),
      ),
    );
  }

  /// 나: the one who looks.
  Widget _me(AppPalette p) => Container(
    padding: const EdgeInsets.symmetric(horizontal: 7, vertical: 1),
    decoration: BoxDecoration(
      color: p.quiet,
      borderRadius: BorderRadius.circular(999),
    ),
    child: Text(
      l10n.usageMe,
      style: uiText(size: 11.5, weight: FontWeight.w600, color: p.muted),
    ),
  );

  String _elapsed(DateTime? since, DateTime now) => since == null
      ? '—'
      : usageDuration(math.max(0, now.difference(since).inMilliseconds));

  /// One person: whether they are connected, and each app they are signed
  /// in from (what they are connected to is in the cards above).
  Widget _person(AppPalette p, UsagePerson person, DateTime now, bool wide) {
    final name = person.account ?? l10n.usageUnknownAccount;
    final busy = person.connections.isNotEmpty;
    final self = person.account != null && person.account == widget.self;
    return Semantics(
      container: true,
      child: _well(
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
                    child: AccountMonogram(
                      label: name,
                      size: 30,
                      neutral: !busy,
                    ),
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
                          KeyedSubtree(
                            key: const Key('monitoring-me'),
                            child: _me(p),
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
      ),
    );
  }

  /// One sign-in under a person: by which app from where, since when and
  /// for how long. Two lines where one is too narrow.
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
      builder: (context, child) => _mine(child!),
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
                          : UsageEnter(
                              key: ValueKey('enter-event-$index'),
                              play:
                                  _opens(
                                    'events-${monitor.day}-${monitor.who}',
                                  ) &&
                                  index < 14,
                              delay: UsageEnter.stagger(index),
                              rise: 8,
                              child: _event(p, shown[index], index, now, wide),
                            ),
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
      if (_zoneNote() case final zone?)
        _note(p, zone, key: const Key('monitoring-zone-note')),
    ];
    // The day as a list or as a timeline, where the server has the latter.
    final lines = monitor.rich && _timelineView;
    final views = !monitor.rich
        ? null
        : SegmentedButton<bool>(
            key: const Key('monitoring-history-view'),
            showSelectedIcon: false,
            segments: [
              ButtonSegment(value: false, label: Text(l10n.usageViewList)),
              ButtonSegment(value: true, label: Text(l10n.usageViewTimeline)),
            ],
            selected: {_timelineView},
            onSelectionChanged: (value) => _showTimeline(value.first),
          );
    if (wide) {
      return _page([
        LayoutBuilder(
          builder: (context, box) {
            final scale = MediaQuery.textScalerOf(context).scale(1);
            // One row where everything fits beside a search of some width.
            if (views == null || box.maxWidth / scale >= 860) {
              return Row(
                children: [
                  stepper,
                  const SizedBox(width: 12),
                  Expanded(child: search),
                  if (views != null) ...[const SizedBox(width: 12), views],
                  if (!lines) ...[const SizedBox(width: 12), kinds],
                ],
              );
            }
            return Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                Row(children: [stepper, const Spacer(), views]),
                const SizedBox(height: 8),
                Row(
                  children: [
                    Expanded(child: search),
                    if (!lines) ...[const SizedBox(width: 12), kinds],
                  ],
                ),
              ],
            );
          },
        ),
        const SizedBox(height: 12),
        if (lines)
          _fill(_timeline(p, wide))
        else
        // 사용자별 beside the list; as a menu above it where the window
        // scrolls as a whole (a list beside a list has no height there).
        ...[if (_tight) ...[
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
          )],
        ...notes,
      ]);
    }
    return _page([
      Align(alignment: Alignment.centerLeft, child: stepper),
      const SizedBox(height: 8),
      if (views != null) ...[
        Align(alignment: Alignment.centerLeft, child: views),
        const SizedBox(height: 8),
      ],
      search,
      if (!lines) ...[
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
      ],
      const SizedBox(height: 10),
      _fill(lines ? _timeline(p, wide) : list),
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
          child: _mine(
            Text(total == null ? l10n.all : l10n.usageEveryone(total)),
          ),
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
        PopupMenuItem(value: 0, child: _mine(Text(_kindName(null)))),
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

  // --- 타임라인 ---------------------------------------------------------------

  void _showTimeline(bool value) {
    if (value == _timelineView) return;
    setState(() {
      _timelineView = value;
      _mark = null;
    });
    _monitor.watchTimeline = value && _tab == MonitoringTab.history;
    if (value && _monitor.timeline.value == null) {
      unawaited(_monitor.readTimeline());
    }
  }

  /// A mark of the timeline by what it is, so the chosen one stays chosen
  /// when the day is read again.
  int _markId(UsageSpan span) => Object.hash(
    span.kind,
    span.startedAt.microsecondsSinceEpoch,
    span.account,
    span.desktopId,
  );

  /// One connection or sign-in in a line of words: who, what, from when to
  /// when, how long and how it ended.
  String _spanWords(UsageSpan span, UsageTimeline day, DateTime now) {
    final end = span.endedAt;
    // A time outside the day says its date.
    String at(DateTime time) =>
        time.isBefore(day.start) || !time.isBefore(day.end)
        ? usageDateTime(time)
        : usageClock(time);
    final length = span.live
        ? math.max(0, now.difference(span.startedAt).inMilliseconds)
        : end?.difference(span.startedAt).inMilliseconds;
    return [
      span.account ?? l10n.usageUnknownAccount,
      span.kind == UsageEventKind.login
          ? l10n.usageKindLogin
          : span.desktopName ?? span.desktopId ?? '—',
      '${at(span.startedAt)} ~ '
          '${span.live
              ? l10n.usageTabNow
              : end == null
              ? '?'
              : at(end)}',
      if (length != null) usageDuration(length),
      usageEndReason(span.event),
      if (span.estimated && !span.live) l10n.usageEstimated,
    ].join(' · ');
  }

  /// 내역 as a picture of the day: a line per person over the 24 hours,
  /// with how many were connected at once on top.
  Widget _timeline(AppPalette p, bool wide) {
    final monitor = _monitor;
    final read = monitor.timeline, data = read.value;
    if (data == null) {
      return _state(
        p,
        failure: read.failure,
        onRetry: () => unawaited(monitor.readTimeline()),
      );
    }
    final now = widget.clock();
    final span = math.max(1, data.end.difference(data.start).inMilliseconds);
    double part(DateTime time) =>
        (time.difference(data.start).inMilliseconds / span).clamp(0.0, 1.0);
    final query = _query.text.trim().toLowerCase();
    final all = data.lanes;
    final lanes = query.isEmpty
        ? all
        : [
            for (final lane in all)
              if ([
                lane.account,
                for (final span in lane.connections) ...[
                  span.desktopName,
                  span.desktopId,
                ],
              ].whereType<String>().any(
                (text) => text.toLowerCase().contains(query),
              ))
                lane,
          ];
    if (lanes.isEmpty) {
      return _state(
        p,
        text: all.isEmpty ? l10n.usageTimelineEmpty : l10n.usageNoMatch,
        key: const Key('monitoring-timeline-empty'),
      );
    }
    final today = data.now.isBefore(data.end) && !data.now.isBefore(data.start);
    final at = today ? part(data.until) : null;
    final hours = usageDayHours(data.start, data.end);
    final total = lanes.fold<int>(0, (sum, lane) => sum + lane.connectedMs);
    // The name beside its line where both have room; with large text the
    // name goes above it, as in a narrow window.
    final scale = MediaQuery.textScalerOf(context).scale(1);
    final beside = wide && scale <= 1.3;
    final nameWidth = beside ? 150.0 * scale : 0.0;
    UsageSpan? chosen;
    List<UsageTimelineMark> marks(UsageLane lane) => [
      for (final span in [...lane.logins, ...lane.connections])
        if (data.within(span) case (final from, final to)?)
          () {
            final id = _markId(span);
            if (id == _mark) chosen = span;
            return UsageTimelineMark(
              id: id,
              from: part(from),
              to: part(to),
              tip: _spanWords(span, data, now),
              name: span.desktopName,
              live: span.live,
              bar: span.kind == UsageEventKind.connection,
            );
          }(),
    ];
    Widget lane(UsageLane lane, int index) {
      final name = lane.account ?? l10n.usageUnknownAccount;
      final who = Row(
        children: [
          ExcludeSemantics(child: AccountMonogram(label: name, size: 20)),
          const SizedBox(width: 8),
          Expanded(
            child: Text(
              name,
              maxLines: 1,
              overflow: TextOverflow.ellipsis,
              style: uiText(size: 13, weight: FontWeight.w600, color: p.ink),
            ),
          ),
          const SizedBox(width: 6),
          Text(
            usageDuration(lane.connectedMs),
            maxLines: 1,
            style: _figures(uiText(size: 12, color: p.muted)),
          ),
          const SizedBox(width: 10),
        ],
      );
      final track = UsageSweep(
        key: ValueKey('sweep-${data.day}'),
        play: _opens('lanes-${data.day}') && index < 14,
        delay: UsageEnter.stagger(index),
        child: UsageTimelineTrack(
          marks: marks(lane),
          now: at,
          hours: hours,
          selected: _mark,
          onSelect: (id) => setState(() => _mark = id == _mark ? null : id),
          surface: p.tileWell,
        ),
      );
      return Semantics(
        container: true,
        child: Container(
          key: ValueKey('monitoring-lane-$name'),
          padding: EdgeInsets.fromLTRB(12, beside ? 2 : 6, 12, beside ? 2 : 4),
          decoration: BoxDecoration(
            border: index == 0
                ? null
                : Border(top: BorderSide(color: p.tileLine)),
          ),
          child: beside
              ? Row(
                  children: [
                    SizedBox(width: nameWidth, child: who),
                    Expanded(child: track),
                  ],
                )
              : Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  mainAxisSize: MainAxisSize.min,
                  children: [who, track],
                ),
        ),
      );
    }

    final rows = [for (final (index, item) in lanes.indexed) lane(item, index)];
    final picked = chosen;
    return _page([
      Padding(
        padding: const EdgeInsets.fromLTRB(2, 0, 2, 6),
        child: Wrap(
          alignment: WrapAlignment.spaceBetween,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 16,
          runSpacing: 4,
          children: [
            Semantics(
              container: true,
              child: Text(
                l10n.usageTimelineCount(lanes.length, usageDuration(total)),
                key: const Key('monitoring-timeline-count'),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: _figures(
                  uiText(size: 12.5, weight: FontWeight.w600, color: p.muted),
                ),
              ),
            ),
            // What the colours are (each mark says its own words as well).
            ExcludeSemantics(
              child: UsageTimelineLegend(
                key: const Key('monitoring-timeline-legend'),
                live: l10n.usageOngoing,
                ended: l10n.usageEnded,
                login: l10n.usageKindLogin,
              ),
            ),
          ],
        ),
      ),
      _fill(
        _well(
          p,
          child: Column(
            key: const Key('monitoring-timeline'),
            crossAxisAlignment: CrossAxisAlignment.stretch,
            mainAxisSize: _tight ? MainAxisSize.min : MainAxisSize.max,
            children: [
              Padding(
                padding: const EdgeInsets.fromLTRB(12, 8, 12, 0),
                child: Row(
                  children: [
                    SizedBox(width: nameWidth),
                    Expanded(
                      child: UsageTimelineAxis(
                        now: at,
                        nowLabel: today ? l10n.usageTabNow : null,
                        hours: hours,
                      ),
                    ),
                  ],
                ),
              ),
              Semantics(
                container: true,
                child: Padding(
                  padding: const EdgeInsets.fromLTRB(12, 0, 12, 6),
                  child: Row(
                    crossAxisAlignment: CrossAxisAlignment.end,
                    children: [
                      if (beside)
                        SizedBox(
                          width: nameWidth,
                          child: Padding(
                            padding: const EdgeInsets.only(bottom: 2),
                            child: Text(
                              l10n.usageAtOnceLabel,
                              maxLines: 1,
                              overflow: TextOverflow.ellipsis,
                              style: uiText(size: 12, color: p.faintText),
                            ),
                          ),
                        ),
                      Expanded(
                        child: UsageAtOnce(
                          steps: [
                            for (final (time, count) in data.atOnce)
                              (part(time), count),
                          ],
                          until: part(data.until),
                          running: today,
                          axis: false,
                          height: 34,
                          surface: p.tileWell,
                          label: beside ? null : l10n.usageAtOnceLabel,
                          tip: (where, count) => l10n.usageAtOnceAt(
                            usageClock(
                              data.start.add(
                                Duration(milliseconds: (span * where).round()),
                              ),
                            ),
                            count,
                          ),
                        ),
                      ),
                    ],
                  ),
                ),
              ),
              Divider(height: 1, thickness: 1, color: p.tileLine),
              if (_tight)
                ...rows
              else
                Expanded(child: ListView(children: rows)),
            ],
          ),
        ),
      ),
      // The mark that was touched, in words (a pointer gets them by resting
      // on a mark as well).
      if (picked != null)
        Padding(
          padding: const EdgeInsets.only(top: 8),
          child: AppStatusLine(
            _spanWords(picked, data, now),
            textKey: const Key('monitoring-timeline-detail'),
            tone: AppTone.neutral,
            size: 12.5,
            maxLines: 2,
          ),
        ),
      if (data.truncated)
        Padding(
          padding: const EdgeInsets.only(top: 8),
          child: AppStatusLine(
            l10n.usageTimelineTruncated,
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
      final chosen = _open == null
          ? null
          : rows.where((row) => (row.key ?? '') == _open).firstOrNull;
      final head = <Widget>[
        Semantics(container: true, child: _statTiles(p, data)),
        const SizedBox(height: 10),
        ..._statCharts(p, data, chosen, wide),
        Semantics(
          container: true,
          child: Padding(
            padding: const EdgeInsets.fromLTRB(2, 12, 2, 6),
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
        ),
      ];
      body = _page([
        _fill(
          CustomScrollView(
            key: const Key('monitoring-stats'),
            shrinkWrap: _tight,
            physics: _still,
            slivers: [
              SliverList.list(children: head),
              if (rows.isEmpty)
                SliverToBoxAdapter(
                  child: SizedBox(
                    height: 150,
                    child: _state(p, text: l10n.usageNoRecordsPeriod),
                  ),
                )
              else
                DecoratedSliver(
                  decoration: BoxDecoration(
                    color: p.tileWell,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: p.tileLine),
                  ),
                  sliver: SliverPadding(
                    padding: const EdgeInsets.all(1),
                    sliver: SliverList.builder(
                      itemCount: rows.length,
                      itemBuilder: (context, index) => ClipRRect(
                        // The well's own corners, on its first and last row.
                        borderRadius: BorderRadius.vertical(
                          top: Radius.circular(index == 0 ? 11 : 0),
                          bottom: Radius.circular(
                            index == rows.length - 1 ? 11 : 0,
                          ),
                        ),
                        child: _rank(
                          p,
                          rows[index],
                          index,
                          top,
                          time,
                          data,
                          wide,
                        ),
                      ),
                    ),
                  ),
                ),
            ],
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
      if (_zoneNote(week: _monitor.stats.value?.weekHours != null)
          case final zone?)
        _note(p, zone, key: const Key('monitoring-zone-note')),
    ]);
  }

  /// How a number stands against the period before: "이전 7일보다 +12%",
  /// "어제 3시간 10분" for one day (a day that is not over is not held
  /// against a whole one), nothing where the period before is not known.
  String? _against(int value, int? before, String Function(int) words) {
    if (before == null) return null;
    final days = _monitor.range.days;
    if (days == 1) return l10n.usageYesterdayValue(words(before));
    if (before == 0) return value == 0 ? null : l10n.usageBeforeNone(days);
    final change = ((value - before) / before * 100).round();
    return l10n.usageVersusBefore(
      days,
      '${change > 0 ? '+' : change < 0 ? '−' : ''}${change.abs()}%',
    );
  }

  /// The period in four numbers: connected time, connections, how many
  /// people, and the most that were connected at once.
  Widget _statTiles(AppPalette p, UsageSummary data) {
    final before = _monitor.statsBefore;
    final days = data.days.length;
    final peak = data.peak, peakAt = data.peakAt;
    final tiles = <(String, String, int, String Function(int), String?)>[
      (
        'time',
        l10n.usageTileTime,
        data.total.connectedMs,
        usageDuration,
        _against(
          data.total.connectedMs,
          before?.total.connectedMs,
          usageDuration,
        ),
      ),
      (
        'connections',
        l10n.usageTileConnections,
        data.total.connections,
        (value) => l10n.usageTimes(value),
        _against(
          data.total.connections,
          before?.total.connections,
          (value) => l10n.usageTimes(value),
        ),
      ),
      (
        'people',
        l10n.usageTilePeople,
        data.people,
        (value) => l10n.usagePeople(value),
        _against(
          data.people,
          before?.people,
          (value) => l10n.usagePeople(value),
        ),
      ),
      if (peak != null)
        (
          'peak',
          l10n.usageTilePeak,
          peak,
          (value) => l10n.usageOpen(value),
          peak == 0 || peakAt == null
              ? null
              : days == 1
              ? usageClock(peakAt)
              : usageDateTime(peakAt),
        )
      else
        (
          'average',
          l10n.usageTileAverage,
          data.total.connectedMs ~/ math.max(1, days),
          usageDuration,
          null,
        ),
    ];
    Widget tile(
      (String, String, int, String Function(int), String?) item,
    ) => Container(
      key: Key('monitoring-stat-${item.$1}'),
      padding: const EdgeInsets.fromLTRB(12, 9, 12, 9),
      decoration: BoxDecoration(
        color: p.tileWell,
        borderRadius: BorderRadius.circular(12),
        border: Border.all(color: p.tileLine),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        mainAxisSize: MainAxisSize.min,
        children: [
          Text(
            item.$2,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: uiText(size: 12, weight: FontWeight.w600, color: p.muted),
          ),
          const SizedBox(height: 2),
          UsageCountText(
            textKey: Key('monitoring-stat-value-${item.$1}'),
            value: item.$3,
            format: item.$4,
            style: uiText(
              size: 19,
              weight: FontWeight.w700,
              color: p.ink,
              height: 1.3,
            ),
          ),
          // The line is there with or without words, so four tiles are one
          // height.
          Text(
            item.$5 ?? ' ',
            key: Key('monitoring-stat-note-${item.$1}'),
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: _figures(uiText(size: 11.5, color: p.faintText)),
          ),
        ],
      ),
    );
    return LayoutBuilder(
      builder: (context, box) {
        final scale = MediaQuery.textScalerOf(context).scale(1);
        Widget row(
          List<(String, String, int, String Function(int), String?)> items,
        ) => Row(
          children: [
            for (final (index, item) in items.indexed) ...[
              if (index > 0) const SizedBox(width: 8),
              Expanded(
                child: _enter(
                  'stat-${item.$1}',
                  tiles.indexOf(item),
                  tile(item),
                  rise: 6,
                ),
              ),
            ],
          ],
        );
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

  /// A chart in its well, under its name (and what stands beside the name).
  Widget _chart(
    AppPalette p, {
    required String title,
    required Widget child,
    Widget? beside,
    Widget? under,
    Key? key,
  }) => Semantics(
    container: true,
    child: _well(
      p,
      child: Padding(
        key: key,
        padding: const EdgeInsets.fromLTRB(12, 9, 12, 10),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          mainAxisSize: MainAxisSize.min,
          children: [
            Row(
              children: [
                Expanded(
                  child: Text(
                    title,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: AppField.labelStyle(p),
                  ),
                ),
                if (beside != null) ...[const SizedBox(width: 8), beside],
              ],
            ),
            const SizedBox(height: 8),
            child,
            if (under != null) ...[const SizedBox(height: 6), under],
          ],
        ),
      ),
    ),
  );

  /// What stands under the columns of [days]: the weekday for a week, the
  /// day of the month for more (the month with it where one begins).
  List<String?> _dayNames(List<String> days) {
    final names = l10n.usageWeekdays.split(',');
    return [
      for (final (index, day) in days.indexed)
        days.length <= 7
            ? names[UsageDay.weekday(day) - 1]
            : index == 0 || UsageDay.dayOfMonth(day) == 1
            ? '${UsageDay.month(day)}/${UsageDay.dayOfMonth(day)}'
            : '${UsageDay.dayOfMonth(day)}',
    ];
  }

  /// A length on a chart's scale: whole hours, or minutes under one.
  String _scaleWords(int ms) => ms >= 3600000 && ms % 3600000 == 0
      ? l10n.usageHours(ms ~/ 3600000)
      : ms >= 3600000
      ? l10n.usageHoursMinutes(ms ~/ 3600000, ms % 3600000 ~/ 60000)
      : l10n.usageMinutes(ms ~/ 60000);

  /// The period as pictures: connected time day by day (hour by hour for
  /// one day) and, for more than a day, by hour of the week. With a row of
  /// the list open, its part of each day stands out.
  List<Widget> _statCharts(
    AppPalette p,
    UsageSummary data,
    UsageRank? chosen,
    bool wide,
  ) {
    final days = data.days, hours = data.weekHours;
    final names = l10n.usageWeekdays.split(',');
    final colors = UsageChartColors(p);
    Widget swatch(Color color, String name) => Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: 9,
          height: 9,
          decoration: BoxDecoration(
            color: color,
            borderRadius: BorderRadius.circular(2),
          ),
        ),
        const SizedBox(width: 5),
        ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 110),
          child: Text(
            name,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: uiText(size: 11.5, color: p.muted),
          ),
        ),
      ],
    );
    Widget? trend;
    if (days.length > 1) {
      trend = _chart(
        p,
        key: const Key('monitoring-trend'),
        title: l10n.usageByDay,
        // Two colours on one chart are named.
        beside: chosen == null
            ? null
            : Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  swatch(colors.series.withValues(alpha: .34), l10n.all),
                  const SizedBox(width: 10),
                  swatch(
                    colors.accent,
                    chosen.name ?? l10n.usageUnknownAccount,
                  ),
                ],
              ),
        child: UsageBars(
          height: _large && !_tight ? 176 : 132,
          values: data.total.daily,
          over: chosen?.daily,
          labels: _dayNames(days),
          scale: _scaleWords,
          value: usageDuration,
          empty: l10n.usageNoTimePeriod,
          tip: (index) => chosen == null
              ? l10n.usageDayBar(
                  usageDayLabel(days[index]),
                  usageDuration(data.total.daily[index]),
                  data.total.dailyConnections[index],
                )
              : '${chosen.name ?? l10n.usageUnknownAccount} · ${l10n.usageDayBar(usageDayLabel(days[index]), usageDuration(chosen.daily[index]), chosen.dailyConnections[index])}',
        ),
      );
    } else if (hours != null) {
      // One day: its 24 hours (the other weekdays of the week hold nothing).
      final day = [
        for (var hour = 0; hour < 24; hour++)
          [for (var d = 0; d < 7; d++) hours[d * 24 + hour]].fold<int>(
            0,
            (sum, value) => sum + value,
          ),
      ];
      trend = _chart(
        p,
        key: const Key('monitoring-trend'),
        title: l10n.usageByHour,
        child: UsageBars(
          height: _large && !_tight ? 176 : 132,
          values: day,
          labels: [for (var hour = 0; hour < 24; hour++) hour % 6 == 0 ? '$hour' : null],
          scale: _scaleWords,
          value: usageDuration,
          empty: l10n.usageNoTimePeriod,
          tip: (hour) => l10n.usageHourValue(hour, usageDuration(day[hour])),
        ),
      );
    }
    Widget? heat;
    if (hours != null && days.length > 1) {
      final busiest = data.busiest;
      heat = _chart(
        p,
        key: const Key('monitoring-heat'),
        title: l10n.usageHeatTitle,
        child: UsageHeatmap(
          hours: hours,
          weekdays: names,
          surface: p.tileWell,
          tip: (day, hour, ms) =>
              l10n.usageHeatCell(names[day], hour, usageDuration(ms)),
        ),
        under: Row(
          children: [
            Expanded(
              child: Text(
                busiest == null
                    ? ''
                    : l10n.usageBusiest(names[busiest.$1], busiest.$2),
                key: const Key('monitoring-busiest'),
                maxLines: 1,
                overflow: TextOverflow.ellipsis,
                style: _figures(uiText(size: 12, color: p.muted)),
              ),
            ),
            const SizedBox(width: 8),
            UsageHeatLegend(
              less: l10n.usageLess,
              more: l10n.usageMore,
              surface: p.tileWell,
            ),
          ],
        ),
      );
    }
    if (trend == null && heat == null) return const [];
    if (trend != null) trend = _enter('trend', 2, trend);
    if (heat != null) heat = _enter('heat', 3, heat);
    if (wide && trend != null && heat != null) {
      return [
        Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Expanded(flex: 5, child: trend),
            const SizedBox(width: 10),
            Expanded(flex: 6, child: heat),
          ],
        ),
      ];
    }
    return [
      ?trend,
      if (trend != null && heat != null) const SizedBox(height: 10),
      ?heat,
    ];
  }

  /// One person or desktop: its place, its connected time as a bar against
  /// the longest and as a part of all, its days as a small line, and,
  /// opened, its days and (a desktop) who used it.
  Widget _rank(
    AppPalette p,
    UsageRank row,
    int index,
    int top,
    int all,
    UsageSummary data,
    bool wide,
  ) {
    final days = data.days;
    final key = row.key ?? '';
    final name = row.name ?? l10n.usageUnknownAccount;
    final open = _open == key;
    final note = _byDesktop
        ? l10n.usageRankDesktop(row.connections, row.users.length)
        : l10n.usageRankUser(row.connections, row.logins);
    final share = top <= 0 ? 0.0 : (row.connectedMs / top).clamp(0.0, 1.0);
    final colors = UsageChartColors(p);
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
              onTap: () {
                setState(() => _open = open ? null : key);
                if (!open) unawaited(_monitor.readCalendar());
              },
              hoverColor: p.hover,
              child: Padding(
                padding: const EdgeInsets.fromLTRB(12, 10, 8, 10),
                child: Row(
                  children: [
                    ExcludeSemantics(
                      child: SizedBox(
                        width: 22,
                        child: Text(
                          '${index + 1}',
                          maxLines: 1,
                          style: _figures(
                            uiText(
                              size: 12.5,
                              weight: FontWeight.w600,
                              color: p.faintText,
                            ),
                          ),
                        ),
                      ),
                    ),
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
                          UsageShareBar(
                            share: share,
                            color: open ? colors.accent : colors.series,
                            track: p.quiet,
                            play:
                                _opens(
                                  'ranks-${_monitor.range.name}-$_byDesktop',
                                ) &&
                                index < 14,
                            delay: UsageEnter.stagger(index),
                          ),
                          const SizedBox(height: 5),
                          Row(
                            children: [
                              Expanded(
                                child: Text(
                                  note,
                                  maxLines: 1,
                                  overflow: TextOverflow.ellipsis,
                                  style: _figures(
                                    uiText(size: 12.5, color: p.muted),
                                  ),
                                ),
                              ),
                              if (all > 0) ...[
                                const SizedBox(width: 10),
                                ExcludeSemantics(
                                  child: Text(
                                    '${(row.connectedMs / all * 100).round()}%',
                                    maxLines: 1,
                                    style: _figures(
                                      uiText(size: 12.5, color: p.muted),
                                    ),
                                  ),
                                ),
                              ],
                            ],
                          ),
                        ],
                      ),
                    ),
                    if (wide && days.length > 1) ...[
                      const SizedBox(width: 14),
                      UsageSparkline(values: row.daily),
                    ],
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
          AnimatedSize(
            duration: MediaQuery.disableAnimationsOf(context)
                ? Duration.zero
                : const Duration(milliseconds: 220),
            curve: Curves.easeOutCubic,
            alignment: Alignment.topCenter,
            child: open
                ? _rankDetail(p, row, data)
                : const SizedBox(width: double.infinity),
          ),
        ],
      ),
    );
  }

  /// A row of names with a bar and a length each.
  Widget _shares(AppPalette p, List<(String, int)> rows) {
    final most = rows.fold<int>(0, (m, row) => math.max(m, row.$2));
    return Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        for (final (name, ms) in rows.take(12))
          Padding(
            padding: const EdgeInsets.only(top: 4),
            child: Row(
              children: [
                Expanded(
                  flex: 4,
                  child: Text(
                    name,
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
                            widthFactor: most <= 0
                                ? 0
                                : (ms / most).clamp(0.0, 1.0),
                            child: ColoredBox(
                              color: UsageChartColors(p).series,
                            ),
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
                    usageDuration(ms),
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
    );
  }

  Widget _rankDetail(AppPalette p, UsageRank row, UsageSummary data) {
    final days = data.days;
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
    // The last twelve weeks of the same person or desktop, where they are
    // read (a row is opened: usage_monitor.dart readCalendar).
    final weeks = _monitor.calendar.value;
    final long = weeks == null
        ? null
        : (_byDesktop ? weeks.desktops : weeks.users)
              .where((other) => other.key == row.key)
              .firstOrNull;
    final names = l10n.usageWeekdays.split(',');
    final months = l10n.usageMonths.split(',');
    // A person: the desktops they were on (as far as the list of desktops
    // tells, which counts registered ones).
    final used = _byDesktop
        ? const <(String, int)>[]
        : [
            for (final desktop in data.desktops)
              for (final user in desktop.users)
                if (user.account == row.key && user.connectedMs > 0)
                  (desktop.name ?? desktop.key ?? '—', user.connectedMs),
          ];
    final calendar = long == null || weeks == null
        ? null
        : Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            mainAxisSize: MainAxisSize.min,
            children: [
              Text(
                l10n.usageLastWeeks(UsageMonitor.calendarWeeks),
                style: AppField.labelStyle(p),
              ),
              const SizedBox(height: 6),
              UsageCalendar(
                key: ValueKey('monitoring-calendar-${row.key ?? ''}'),
                values: long.daily,
                weekdays: names,
                surface: p.tileWell,
                month: (index) =>
                    index < weeks.days.length &&
                        (index == 0 ||
                            UsageDay.dayOfMonth(weeks.days[index]) == 1)
                    ? months[UsageDay.month(weeks.days[index]) - 1]
                    : null,
                tip: (index) => l10n.usageDayValue(
                  usageDayLabel(weeks.days[index]),
                  usageDuration(long.daily[index]),
                ),
              ),
            ],
          );
    // Who was on a desktop, or which desktops a person was on.
    final shares = row.users.isEmpty && used.isEmpty
        ? null
        : Column(
            crossAxisAlignment: CrossAxisAlignment.stretch,
            mainAxisSize: MainAxisSize.min,
            children: [
              if (row.users.isNotEmpty) ...[
                Text(l10n.usageWhoUsed, style: AppField.labelStyle(p)),
                _shares(p, [
                  for (final user in row.users)
                    (
                      user.account ?? l10n.usageUnknownAccount,
                      user.connectedMs,
                    ),
                ]),
              ],
              if (row.users.isNotEmpty && used.isNotEmpty)
                const SizedBox(height: 12),
              if (used.isNotEmpty) ...[
                Text(l10n.usageDesktopsUsed, style: AppField.labelStyle(p)),
                _shares(p, used..sort((a, b) => b.$2.compareTo(a.$2))),
              ],
            ],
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
              if (days.length > 1 && row.daysUsed > 0)
                fact(
                  l10n.usageTileAverage,
                  usageDuration(row.connectedMs ~/ row.daysUsed),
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
            UsageBars(
              key: ValueKey('monitoring-days-${row.key ?? ''}'),
              height: 84,
              values: row.daily,
              labels: _dayNames(days),
              scale: _scaleWords,
              value: usageDuration,
              tip: (index) => l10n.usageDayBar(
                usageDayLabel(days[index]),
                usageDuration(row.daily[index]),
                row.dailyConnections[index],
              ),
            ),
          ],
          if (calendar != null || shares != null) ...[
            const SizedBox(height: 12),
            // Side by side where there is room for both.
            LayoutBuilder(
              builder: (context, box) {
                if (calendar != null && shares != null && box.maxWidth >= 620) {
                  return Row(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      calendar,
                      const SizedBox(width: 36),
                      Expanded(child: shares),
                    ],
                  );
                }
                return Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    ?calendar,
                    if (calendar != null && shares != null)
                      const SizedBox(height: 12),
                    ?shares,
                  ],
                );
              },
            ),
          ],
        ],
      ),
    );
  }

}

/// One thing that happened today: a sign-in or a connection that began or
/// ended.
class _FeedItem {
  _FeedItem(this.span, this.begin)
    : time = begin ? span.startedAt : span.endedAt!,
      id =
          '${span.kind.name}|${span.account ?? ''}|${span.desktopId ?? ''}|'
          '${span.startedAt.microsecondsSinceEpoch}|${begin ? 'b' : 'e'}';
  final UsageSpan span;
  final bool begin;
  final DateTime time;
  final String id;

  /// As many as the board lists.
  static const most = 60;
}
