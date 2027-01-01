import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'ui/themed_app.dart';
import 'data/appearance_settings.dart';
import 'ui/sign_in_screen.dart';
import 'ui/mfa_login_dialog.dart';
import 'ui/mfa_account_dialog.dart';
import 'data/mfa_account_host.dart';
import 'data/console_browser.dart';
import 'ui/workspace_shell.dart';
import 'data/broker_api.dart';
import 'data/preview_desktops.dart';
import 'models/desktop_id.dart' show desktopNamed;
import 'models/desktop_machine.dart';
import 'models/desktop_organize.dart' show DesktopGroup, DesktopGroupDraft;
import 'data/login_memory.dart';
import 'data/own_sign_in.dart';
import 'data/remote_session.dart';
import 'data/track_stream.dart';
import 'data/initial_viewport.dart';
import 'models/stream_options.dart';
import 'data/desktop_watch.dart';
import 'data/earlier_ends.dart';
import 'data/notices.dart';
import 'data/usage_monitor.dart';
import 'ui/monitoring_window.dart';
import 'models/vm_resources.dart';
import 'data/console_resume.dart';
import 'data/session_windows.dart';
import 'data/session_renewal.dart';
import 'data/session_activity.dart';
import 'ui/session_access_boundary.dart';
import 'data/update_handoff.dart';
import 'data/client_tray.dart';
import 'data/desktop_mapping.dart';
import 'data/launcher_memory.dart';
import 'data/input_method_state.dart';
import 'data/session_guide_memory.dart';
import 'data/desktop_thumbnails.dart';
import 'data/desktop_previews.dart';
import 'data/product_updates.dart';
import 'ui/bulk_host_update_dialog.dart';
import 'models/session_display_mode.dart';

import 'package:flutter/foundation.dart';
import 'l10n/l10n.dart';

/// How often the list is read while the live channel is not connected.
const windowsFallbackListRead = Duration(seconds: 10);

/// The longest wait for the server to end the sign-in when the program exits
/// (the same limit as the Android app's 완전 종료).
const exitSignOutLimit = Duration(seconds: 3);

/// Windows ending the session (logoff, shutdown) gives the program 2 s
/// (kSessionEndWaitMs in the runner) before it ends it. Each remote window is
/// asked to close and sends the end of its connection at once; the sign-out
/// does not wait past [windowsEndingCloseLimit] for one still closing, and the
/// server has [windowsEndingSignOutLimit] to answer it.
const windowsEndingCloseLimit = Duration(milliseconds: 1000);
const windowsEndingSignOutLimit = Duration(milliseconds: 800);

/// Before the program ends (완전 종료, the app's own update, Windows ending
/// the session): the remote windows close through their own cleanup first,
/// as for 로그아웃, so none of them ends as signed out; then the sign-in ends
/// at the server. A server that does not answer does not keep the program
/// open.
Future<void> endSignInBeforeExit({
  Future<void> Function()? closeWindows,
  required Future<void> Function() signOut,
  bool windowsEnding = false,
}) async {
  if (closeWindows != null) {
    try {
      final closing = closeWindows();
      await (windowsEnding ? closing.timeout(windowsEndingCloseLimit) : closing);
    } catch (_) {
      // The native exit closes what is left.
    }
  }
  await signOut().timeout(
    windowsEnding ? windowsEndingSignOutLimit : exitSignOutLimit,
  );
}

class MultitapApp extends StatefulWidget {
  const MultitapApp({
    super.key,
    this.api,
    this.enableDemo = false,
    this.serverOrigin,
    this.onServerChanged,
    this.loginMemory = const NoopLoginMemory(),
    this.ownSignIn,
    this.desktopWatchFactory,
    this.appearance,
    this.launcherMemory,
    this.thumbnails,
    this.updateCheck,
    this.hostUpdateReleaseLoader,
    this.confirmExit = false,
    this.tray,
    this.sessionRetryDelay = const Duration(seconds: 15),
    this.sessionRenewalLead = const Duration(minutes: 5),
    this.clock = DateTime.now,
  });
  final BrokerApi? api;

  /// Wait between silent sign-in attempts while the broker is unreachable,
  /// and how long before the expiry the session is renewed.
  final Duration sessionRetryDelay, sessionRenewalLead;

  /// The time source of session lifetimes (tests substitute a virtual one).
  final DateTime Function() clock;

  /// Ask before the main window closes (the Windows client).
  final bool confirmExit;

  /// The notification-area hand-off of the Windows client's main window;
  /// the native one when null and [confirmExit] is set.
  final ClientTray? tray;

  /// The newer client version on a server's public catalog, or null; the
  /// header's update badge. None when null. It throws when the catalog
  /// could not be read (the badge then keeps its last state).
  final Future<String?> Function(String server)? updateCheck;
  @visibleForTesting
  final Future<ProductRelease?> Function(String server)?
  hostUpdateReleaseLoader;

  /// Last-frame pictures of streamed desktops; none when null.
  final DesktopThumbnails? thumbnails;

  /// Last desktop and per-desktop streaming mode; per process when null.
  final LauncherMemory? launcherMemory;
  final bool enableDemo;
  final Uri? serverOrigin;
  final Future<void> Function(Uri)? onServerChanged;
  final LoginMemory loginMemory;

  /// When this PC last signed in, so its own sign-in is not asked about.
  final OwnSignIn? ownSignIn;
  final DesktopWatchFactory? desktopWatchFactory;
  final AppAppearance? appearance;

  @override
  State<MultitapApp> createState() => _MultitapAppState();
}

class _MultitapAppState extends State<MultitapApp> with WidgetsBindingObserver {
  late final AppAppearance _appearance = widget.appearance ?? AppAppearance();
  late final LauncherMemory _launcherMemory =
      widget.launcherMemory ?? SessionLauncherMemory();
  // Shared with the app shell: it listens for "the window went to the tray",
  // and the sign-in lapse raises a balloon while the window rests there.
  late final ClientTray? _tray = widget.confirmExit
      ? (widget.tray ?? ClientTray.windows())
      : null;
  bool _previewOpen = false;
  late Uri? _origin = widget.serverOrigin;

  /// The API of [_origin], made when it is first needed (a sign-in).
  /// [_madeApi] is the one that exists, and closing looks only there: an API
  /// cannot be made for an HTTP address whose approval is gone, and saving
  /// another address removes the previous one's approval.
  BrokerApi? _madeApi;
  bool _apiMade = false;
  BrokerApi? get _api {
    if (!_apiMade) {
      final origin = _origin;
      _madeApi = widget.api ?? (origin == null ? null : _newApi(origin));
      _apiMade = true;
    }
    return _madeApi;
  }

  set _api(BrokerApi? value) {
    _madeApi = value;
    _apiMade = true;
  }

  // One per run: another server address does not tell it again.
  static final _earlierEnds = EarlierEnds();
  HttpBrokerApi _newApi(Uri origin) => HttpBrokerApi(
    origin: origin,
    enableDiagnostics: true,
    requestTextInput: true,
    requestDisplayScaleControl: true,
    requestPrint: true,
    requestUdpMedia: true,
    requestAudioOpus: true,
    requestPcLoginReplacement: true,
    requestStreamTakeoverContext: true,
    earlierEnds: _earlierEnds,
    ownSignIn: widget.ownSignIn,
  );
  BrokerSession? _session;

  /// The app's own update has just reopened it: it may sign in once by itself
  /// ([_signInAfterUpdate]), unless a person does so first or changes the
  /// server.
  bool _updated = false;

  /// The sign-in whose password change is out: it keeps no live channel and
  /// reads no list until the answer (see [_changePassword]).
  BrokerSession? _changingPassword;
  late final _mfa = MfaAccountHost(clock: widget.clock);
  late final _sessionAccess = SessionActivity(clock: widget.clock);
  String? _authenticationOwner;
  Future<void> _authenticationBound = Future<void>.value();
  int _authenticationRevision = 0;
  Future<void> _authenticationRetirement = Future<void>.value();
  List<DesktopMachine> _desktops = [];

  /// This account's desktop groups from the last list read of [_groupsOf]
  /// (null: the broker keeps none).
  List<DesktopGroup>? _groups;
  BrokerSession? _groupsOf;
  List<DesktopGroup>? get _shownGroups =>
      _groupsOf != null && _groupsOf == _session ? _groups : null;
  _HostBatchScope? _hostBatch;
  int _assignedReadSequence = 0;
  bool _busy = false;
  String? _error;
  String? _listFailure;
  Timer? _expiry;
  Timer? _powerRefresh;
  int _fallbackTicks = 0;
  final _powerRequests = <String, int>{};

  /// The broker's stop permission from the latest answer to this client's
  /// running power request (a listing read meanwhile predates it).
  final _powerCanStop = <String, bool>{};

  /// When this client asked for each power task still running (its own
  /// clock): the launcher counts the wait from it. Replaced, never mutated,
  /// so the launcher sees the change.
  Map<String, DateTime> _powerStarted = const {};
  int _powerSequence = 0;
  final _displayRequests = <String>{};
  int _listSequence = 0;
  int? _quietRefreshOwner, _manualRefreshOwner;
  int _quietFailures = 0;
  DateTime? _quietRetryAt;
  bool get _quietRefreshing => _quietRefreshOwner != null;

  /// A broker update restarting the server: list reads wait through it.
  late final _restartWait = ServerRestartWait(clock: () => widget.clock());
  Timer? _restartRetry;

  /// A refresh the user pressed is waiting through that restart (one line).
  bool _restartShown = false;
  bool _foreground = true;

  /// The launcher waits for a desktop to connect to it by itself (켜고 연결).
  bool _startWaits = false;

  /// Whether the list is kept up to date by itself: while it can be seen, and
  /// while a desktop is waited for, so that it opens when it is ready and not
  /// when the window is shown again.
  bool get _followsList => _foreground || _startWaits;

  void _followStarts(bool waits) {
    _startWaits = waits;
    // Not from within the launcher's build, which may be what ended the wait.
    scheduleMicrotask(() {
      if (!mounted || _foreground) return;
      _startWaits ? _startDesktopUpdates() : _stopDesktopUpdates();
    });
  }
  DesktopUpdates? _desktopUpdates;
  StreamSubscription<void>? _desktopChanges, _catalogFeed;
  StreamSubscription<String>? _terminalAuthFeed;

  /// 공지 (data/notices.dart): this sign-in's notices, the live channel's
  /// `notices` pushes, and the notice last said in a tray balloon.
  NoticeCenter? _notices;
  StreamSubscription<void>? _noticeFeed;
  String? _noticeBalloon;

  /// both-devices-v1: what else the account is signed in on, as the live
  /// channel of the sign-in with this token said it last. Kept while the
  /// channel is away (the window in the tray, a cut); its first answer after
  /// that says what is now.
  ({String token, Set<OtherDevice> devices})? _signedInToo;
  StreamSubscription<Set<OtherDevice>>? _othersFeed;
  OtherDevice? get _otherDevice {
    final others = _signedInToo;
    return others == null || others.token != _session?.token
        ? null
        : others.devices.firstOrNull;
  }

  /// Signs the account out on its other device; a failure is the caller's to
  /// say.
  Future<void> _signOutOther() async {
    final session = _session, api = _api;
    if (session == null || api is! OtherDevicesBrokerApi) {
      throw const BrokerException('session_expired', 401);
    }
    try {
      await (api as OtherDevicesBrokerApi).signOutOthers(session.token);
    } on BrokerException catch (error) {
      if (mounted && _session == session) {
        if (error.status == 401 ||
            pcLoginTerminalCode(error.code, error.status) != null) {
          _expired(error);
        } else if (error.status == 404) {
          // A server put back to a version without this button does not say
          // what else the account is signed in on either: the line goes.
          setState(() => _signedInToo = null);
        }
      }
      rethrow;
    }
    // The live channel says so too, a moment later.
    if (mounted && _session == session) setState(() => _signedInToo = null);
  }

  /// 모니터링 (ui/monitoring_window.dart): for an administrator, where the
  /// server's list of desktops offered it to this sign-in. The window closes
  /// by itself once that sign-in is no longer the app's.
  void Function(BuildContext, bool)? _monitoringCallback() {
    final api = _api, session = _session;
    if (session == null ||
        !session.isAdministrator ||
        api is! UsageBrokerApi ||
        !(api as UsageBrokerApi).monitoringOffered(session.token)) {
      return null;
    }
    final token = session.token;
    // [pictures]: the launcher shows desktop pictures (they can be turned
    // off there); the cards of 지금 then show them too, from the same source.
    return (context, pictures) => unawaited(
      showMonitoring(
        context,
        api: api as UsageBrokerApi,
        token: token,
        self: session.username,
        current: () => mounted && _session?.token == token,
        previews: pictures ? _previewSource : null,
        machines: () => _desktops,
      ),
    );
  }

  void _bindNotices(BrokerSession session) {
    _releaseNotices();
    final api = _api;
    if (api is! NoticeBrokerApi) return;
    final center = NoticeCenter(
      api: api as NoticeBrokerApi,
      token: session.token,
      // While the live channel is up it says when to read; the timer is the
      // fallback (the window in the tray keeps no channel).
      pushConnected: () => _liveChannel.value,
    );
    _notices = center;
    center.addListener(_noticesChanged);
    center.start();
  }

  void _releaseNotices() {
    final center = _notices;
    _notices = null;
    _noticeBalloon = null;
    center?.removeListener(_noticesChanged);
    center?.dispose();
  }

  /// The window rests in the tray: a notice that arrives is said in a tray
  /// balloon (its title only); its banner waits for the window.
  void _noticesChanged() {
    final banner = _notices?.banner;
    if (banner == null || _foreground || banner.id == _noticeBalloon) return;
    _noticeBalloon = banner.id;
    final shown = _tray?.balloon(l10n.notice(banner.title));
    if (shown != null) unawaited(shown.catchError((Object _) => false));
  }
  StreamSubscription<List<LiveResourceSample>>? _resourceFeed;

  /// tray-desktops-v1: what the tray icon's menu names now.
  List<TrayDesktop> _trayDesktops = const [];

  /// The desktop chosen there last, for the desktop list to start.
  DesktopChoice? _trayChoice;
  int _trayChoiceSerial = 0;

  /// Every change of the list or of the sign-in goes through here, so the menu
  /// never names a desktop of an account that has left.
  @override
  void setState(VoidCallback fn) {
    super.setState(fn);
    _offerTrayDesktops();
  }

  void _offerTrayDesktops() {
    final tray = _tray, origin = _origin;
    if (tray is! TrayDesktops) return;
    final next = _session == null || origin == null
        ? const <TrayDesktop>[]
        : trayDesktopsOf(_desktops, origin);
    if (listEquals(next, _trayDesktops)) return;
    _trayDesktops = next;
    unawaited(
      (tray as TrayDesktops).showDesktops(next).catchError((Object _) {}),
    );
  }

  /// A desktop was chosen in the tray menu and the window is back on screen.
  /// While it rested nothing kept the list current, so the list is read first;
  /// a server that does not answer soon leaves what is known.
  Future<void> _desktopFromTray(String desktopId) async {
    final session = _session, serial = ++_trayChoiceSerial;
    if (!mounted || session == null || _previewOpen || _signingOut) return;
    await _refresh(
      quiet: true,
      force: true,
    ).timeout(_trayListWait, onTimeout: () {});
    if (!mounted ||
        _session != session ||
        _signingOut ||
        serial != _trayChoiceSerial) {
      return;
    }
    // With the list, in one build: the choice is answered from what was read.
    setState(() => _trayChoice = (id: desktopId, serial: serial));
  }

  static const _trayListWait = Duration(seconds: 3);

  /// The broker said the public download catalog changed (update badges).
  final _catalogPushes = StreamController<void>.broadcast();
  final _liveChannel = ValueNotifier<bool>(false);
  VoidCallback? _liveListener;
  int _listGeneration = 1;
  int _desktopRevision = 0, _appliedDesktopRevision = 0;
  int _localMonitors = 0;

  /// The signed-in account's picture folder and the launcher's view of it.
  String? _thumbnailKey;
  ThumbnailSource? _thumbnailSource;

  /// The broker's launcher pictures for this sign-in (desktop-preview-v1).
  DesktopPreviewSource? _previewSource;
  StreamSubscription<ThumbnailUpdate>? _thumbnailNotices;
  int _thumbnailObservationRevision = 0;
  bool get _detachedWindows =>
      !kIsWeb &&
      defaultTargetPlatform == TargetPlatform.windows &&
      _api is HttpBrokerApi;

  final _browserConsolePending = <String>{};
  Future<void> _endConsoles(String desktopId) async {
    final api = _api, login = _session;
    if (api is! ConsoleTakeoverBrokerApi || login == null) {
      throw const BrokerException('session_expired', 401);
    }
    await (api as ConsoleTakeoverBrokerApi).endConsoles(login.token, desktopId);
  }

  /// A stream window's "Console로 열기": the user pressed it there, so no
  /// second question here. A refusal is said in a tray notice, since this
  /// window may be behind the stream window.
  Future<void> _consoleFromSessionWindow(String desktopId) async {
    // The window may have been opened while the desktop had another id.
    final machine = desktopNamed(
      _desktops,
      has: (m) => m.id == desktopId,
      had: (m) => m.formerId == desktopId,
    );
    if (!mounted || _previewOpen || machine == null) return;
    try {
      if (machine.kind != MachineKind.vm) {
        throw const BrokerException('desktop_not_found', 404);
      }
      await _openNegotiatedConsole(machine);
    } catch (error) {
      final text = error is BrokerException
          ? error.message
          : l10n.couldntOpenConsoleWindow;
      await _tray?.balloon(text).catchError((Object _) => false);
    }
  }

  Future<SessionWindowOpenResult?> _openNegotiatedConsole(
    DesktopMachine machine,
  ) async {
    final api = _api, login = _session, origin = _origin;
    await _authenticationReady();
    if (!_sessionAccess.check() || _session != login) {
      throw const BrokerException('session_expired', 401);
    }
    if (api == null ||
        login == null ||
        origin == null ||
        !login.expiresAt.isAfter(widget.clock())) {
      throw const BrokerException('session_expired', 401);
    }
    if (origin.scheme != 'https') {
      throw const BrokerException('console_browser_https_required');
    }
    if (!_browserConsolePending.add(machine.id)) return null;
    try {
      final assigned = await api.desktops(login.token);
      if (!mounted ||
          _api != api ||
          _session != login ||
          _origin != origin ||
          !login.expiresAt.isAfter(widget.clock())) {
        throw const BrokerException('session_expired', 401);
      }
      final matches = assigned.where((item) => item.id == machine.id).toList();
      if (matches.length != 1 || matches.single.kind != 'vm') {
        throw const BrokerException('desktop_not_found', 404);
      }
      if (machineFromBroker(matches.single).withoutProxmox) {
        throw const BrokerException('proxmox_not_configured', 409);
      }
      ConsoleBrowser.requireSupport(
        origin,
        supported: matches.single.consoleWebViewSupported,
      );
      if (api is! ConsoleWebViewBrokerApi) {
        throw const BrokerException('console_webview_update_required');
      }
      await const ConsoleBrowser.windows().open(
        origin,
        machine.id,
        api: api as ConsoleWebViewBrokerApi,
        token: login.token,
        current: () =>
            mounted &&
            _api == api &&
            _session == login &&
            _origin == origin &&
            login.expiresAt.isAfter(widget.clock()),
      );
      return null;
    } finally {
      _browserConsolePending.remove(machine.id);
    }
  }

  /// spare-window-v1: while "연결할까요?" is on the screen (null: the answer was
  /// no). Only this PC works; the server is asked nothing before the answer.
  void _prepareWindow(DesktopMachine? machine) {
    final origin = _origin;
    if (machine == null) {
      unawaited(SessionWindows.discardPrepared());
    } else if (origin != null && _session != null && !machine.samePc) {
      unawaited(
        SessionWindows.prepare(
          origin: origin,
          desktopId: machine.id,
          name: machine.name,
          formerId: machine.formerId,
        ),
      );
    }
  }

  /// A desktop whose window is open and connected: that window comes forward.
  Future<bool> _showWindow(DesktopMachine machine) async {
    final origin = _origin;
    return origin != null && await SessionWindows.front(origin, machine.id);
  }

  Future<SessionWindowOpenResult?> _openWindow(
    DesktopMachine machine,
    SessionDisplayMode mode,
    StreamOptions options,
  ) async {
    final session = _session, origin = _origin;
    await _authenticationReady();
    if (!_sessionAccess.check() || _session != session) {
      throw const BrokerException('session_expired', 401);
    }
    if (session == null ||
        origin == null ||
        !session.expiresAt.isAfter(widget.clock())) {
      throw const BrokerException('session_expired', 401);
    }
    if (!_desktops.any((desktop) => desktop.id == machine.id)) {
      throw const BrokerException('desktop_not_found', 404);
    }
    if (machine.kind == MachineKind.pc && !machine.localPcApproved) {
      throw const BrokerException('desktop_not_found', 404);
    }
    _refuseSamePc(machine.id);
    if (machine.samePc) throw const BrokerException('same_pc');
    return SessionWindows.open(
      SessionWindowLaunch(
        origin: origin,
        token: session.token,
        expiresAt: session.expiresAt,
        pcSessionPolicy: session.pcSessionPolicy,
        authenticationOwner: _authenticationOwner,
        sessionAccess: _sessionAccess.policy,
        desktopId: machine.id,
        name: machine.name,
        localPcApproved: machine.localPcApproved,
        mode: mode,
        options: options,
        thumbnailKey: _thumbnailKey,
        thumbnailEpoch: _thumbnailKey == null
            ? null
            : widget.thumbnails?.allowedEpoch(_thumbnailKey!, machine.id),
        guideAccountKey: sessionGuideAccountKey(origin, session.accountId),
        requestedAt: DateTime.now(),
      ),
      formerId: machine.formerId,
    );
  }

  void _bindThumbnails(BrokerSession session) {
    _bindNotices(session); // every sign-in passes here
    unawaited(_thumbnailNotices?.cancel());
    _thumbnailNotices = null;
    final api = _api;
    _previewSource = api is DesktopPreviewBrokerApi
        ? BrokerDesktopPreviews(api as DesktopPreviewBrokerApi, session.token)
        : null;
    final store = widget.thumbnails, origin = _origin;
    final account = session.accountId;
    if (store == null || origin == null || account == null) {
      _thumbnailKey = null;
      _thumbnailSource = null;
      return;
    }
    final key = thumbnailAccountKey(origin, account);
    _thumbnailKey = key;
    store.suspendAccount(key);
    _thumbnailNotices = SessionWindows.thumbnailUpdates.listen((notice) {
      if (_thumbnailKey == key && notice.key == key) store.acceptNotice(notice);
    });
    _thumbnailSource = AccountThumbnails(store, key);
    // Another account or server signed in: earlier pictures are removed.
    unawaited(store.retainOnly(key).catchError((Object _) {}));
  }

  /// Sign-out removes the account's pictures; expiry or a password change
  /// keeps them for the same account's next sign-in.
  void _releaseThumbnails({required bool delete}) {
    _releaseNotices(); // every sign-out passes here
    unawaited(_thumbnailNotices?.cancel());
    _thumbnailNotices = null;
    final store = widget.thumbnails, key = _thumbnailKey;
    if (store != null && key != null) store.suspendAccount(key);
    _thumbnailObservationRevision++;
    _thumbnailKey = null;
    _thumbnailSource = null;
    _previewSource = null;
    if (delete && store != null && key != null) {
      unawaited(store.forget(key).catchError((Object _) {}));
    }
  }

  void _withdrawThumbnailPolicies() {
    _thumbnailObservationRevision++;
    final key = _thumbnailKey;
    if (key != null) widget.thumbnails?.suspendAccount(key);
  }

  /// Only the winning authenticated inventory response establishes Host policy.
  /// Native notices, resource pushes and cached DesktopMachine copies do not.
  void _applyThumbnailPolicies(List<DesktopMachine> machines) {
    final store = widget.thumbnails, key = _thumbnailKey;
    if (store == null || key == null) return;
    store.retainDesktops(key, {for (final machine in machines) machine.id});
    for (final machine in machines) {
      final retired = store.observePrivacy(
        key,
        machine.id,
        machine.thumbnailPrivacy,
      );
      for (final epoch in retired) {
        unawaited(SessionWindows.invalidateThumbnail(key, machine.id, epoch));
      }
    }
  }

  void _retireWindows() {
    if (_detachedWindows) {
      final closing = SessionWindows.closeAll(
        'session_expired',
      ).catchError((Object _) {});
      // The next sign-in waits for these windows as after a forced sign-out:
      // the native side refuses a new owner while they close.
      _authenticationRetirement = Future.wait([
        _authenticationRetirement,
        closing,
      ]).then((_) {});
    }
  }

  /// This sign-in's native binding. One refused while an earlier sign-in's
  /// windows were still closing (they can outlast the 15-second close limit)
  /// is asked again here, so desktops open and the idle deadline reaches them.
  Future<void> _authenticationReady() async {
    final bound = _authenticationBound;
    try {
      await bound;
    } catch (_) {
      if (!identical(bound, _authenticationBound)) return _authenticationBound;
      final owner = _authenticationOwner, session = _session;
      if (!_detachedWindows || owner == null || session == null) rethrow;
      final again = SessionWindows.bindAuthentication(
        owner,
        _sessionAccess.policy ?? session.sessionAccess,
      );
      _authenticationBound = again;
      unawaited(again.catchError((Object _) {}));
      await again;
    }
  }

  void _invalidateListReads({bool resetSession = false}) {
    _listSequence++;
    _quietRefreshOwner = null;
    if (resetSession) {
      _manualRefreshOwner = null;
      _desktopRevision = _appliedDesktopRevision = 0;
      _listFailure = null;
      _quietRetryAt = null;
      _quietFailures = 0;
      _restartRetry?.cancel();
      _restartWait.reset();
      _restartShown = false;
    }
  }

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _updated = UpdateNotices.instance.current?.updated ?? false;
    final tray = _tray;
    if (tray is TrayDesktops) {
      (tray as TrayDesktops).attachDesktops(
        (id) => unawaited(_desktopFromTray(id)),
      );
    }
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    _foreground = lifecycle == null || _visible(lifecycle);
    _powerRefresh = Timer.periodic(const Duration(seconds: 2), (_) {
      if (_session != null &&
          _foreground &&
          _desktops.any(
            (vm) => vm.resources.expired(DateTime.now(), after: _sampleLife),
          )) {
        setState(
          () => _desktops = [
            for (final vm in _desktops)
              vm.resources.expired(DateTime.now(), after: _sampleLife)
                  ? vm.withResources(vm.resources.asStale())
                  : vm,
          ],
        );
      }
      if (_session != null &&
          _followsList &&
          !_busy &&
          !_quietRefreshing &&
          _powerRequests.isEmpty &&
          _displayRequests.isEmpty) {
        // Push first: while the live channel is connected the broker says
        // when anything changed (its state machine, server/src/vm-state.mjs),
        // and this timer only reads a change it could not read before. While
        // the channel is down the list is read gently, never every 2 s.
        if (_desktopUpdates?.connected == true) {
          _fallbackTicks = 0;
          // A failed read is read again too, after the wait it set: the
          // channel has nothing new to say about it.
          if (_desktopRevision != _appliedDesktopRevision ||
              _listFailure != null) {
            unawaited(_refresh(quiet: true));
          }
        } else if (++_fallbackTicks >= windowsFallbackListRead.inSeconds ~/ 2) {
          _fallbackTicks = 0;
          unawaited(_refresh(quiet: true));
        }
      }
    });
    _readLocalDisplays();
  }

  Timer? _displayRead;

  /// How long a CPU/RAM sample stays current: the live channel pushes a new
  /// one about every 5 s, so silence for 20 s means the broker's read failed;
  /// without the channel only the gentle fallback list read refreshes it.
  Duration get _sampleLife => _desktopUpdates?.connected == true
      ? const Duration(seconds: 20)
      : windowsFallbackListRead + const Duration(seconds: 5);

  /// Pushed values replace the tile's CPU/RAM/uptime without a list read.
  void _applyResources(List<LiveResourceSample> samples) {
    if (!mounted || _session == null || _desktops.isEmpty) return;
    final byId = {for (final sample in samples) sample.id: sample};
    if (!_desktops.any((vm) => byId.containsKey(vm.id))) return;
    setState(
      () => _desktops = [
        for (final vm in _desktops)
          byId.containsKey(vm.id)
              ? vm.withResources(byId[vm.id]!.resources ?? const VmResources())
              : vm,
      ],
    );
  }

  /// A list read that predates a pushed sample must not bring older values back.
  List<DesktopMachine> _keepNewerResources(List<DesktopMachine> next) {
    final previous = {for (final vm in _desktops) vm.id: vm.resources};
    return [
      for (final vm in next)
        switch ((previous[vm.id]?.checkedAt, vm.resources.checkedAt)) {
          (final DateTime before, final DateTime after)
              when before.isAfter(after) && !previous[vm.id]!.stale =>
            vm.withResources(previous[vm.id]!),
          _ => vm,
        },
    ];
  }

  /// This PC's monitor count ("모든 모니터" for independent streaming
  /// outputs). Read again after a display or window change and on returning
  /// to the foreground, so a monitor plugged in later is offered without
  /// restarting the app. No answer counts as none.
  void _readLocalDisplays() {
    unawaited(
      const MethodChannel('multitap/window')
          .invokeMethod<int>('localMonitorCount')
          .then((count) => count ?? 0, onError: (Object _) => 0)
          .then((count) {
            if (mounted && count != _localMonitors) {
              setState(() => _localMonitors = count);
            }
          }),
    );
  }

  @override
  void didChangeMetrics() {
    _displayRead?.cancel();
    _displayRead = Timer(const Duration(milliseconds: 500), _readLocalDisplays);
  }

  /// Resumed or merely unfocused: the window can still be seen.
  static bool _visible(AppLifecycleState state) =>
      state == AppLifecycleState.resumed || state == AppLifecycleState.inactive;

  void _startDesktopUpdates() {
    final session = _session, origin = _origin;
    if (!_followsList ||
        session == null ||
        origin == null ||
        _desktopUpdates != null ||
        _changingPassword == session ||
        (widget.desktopWatchFactory == null && _api is! HttpBrokerApi)) {
      return;
    }
    try {
      final updates =
          widget.desktopWatchFactory?.call(origin, session.token) ??
          BrokerDesktopWatch(origin: origin, token: session.token);
      _desktopUpdates = updates;
      var wasConnected = false;
      void sync() {
        if (_session != session || _desktopUpdates != updates) return;
        if (wasConnected && !updates.connected) _withdrawThumbnailPolicies();
        // The channel is (back) up: read what was sent meanwhile.
        if (!wasConnected && updates.connected) _notices?.signal();
        wasConnected = updates.connected;
        _liveChannel.value = updates.connected;
      }

      _liveListener = sync;
      updates.addListener(sync);
      _desktopChanges = updates.changes.listen(
        (_) {
          if (!mounted || _session != session || _desktopUpdates != updates) {
            return;
          }
          _desktopRevision++;
          // This notice may be a lock/logoff or assignment change; cached
          // permission cannot stay visible while its new snapshot is pending.
          _withdrawThumbnailPolicies();
          if (_followsList &&
              !_busy &&
              !_quietRefreshing &&
              _powerRequests.isEmpty &&
              _displayRequests.isEmpty) {
            unawaited(_refresh(quiet: true));
          }
        },
        onError: (Object _, StackTrace _) {
          if (_session == session && _desktopUpdates == updates) {
            _stopDesktopUpdates();
          }
        },
        onDone: () {
          if (_session == session && _desktopUpdates == updates) {
            _stopDesktopUpdates();
          }
        },
      );
      if (updates is LiveDesktopFeeds) {
        final feeds = updates as LiveDesktopFeeds;
        _resourceFeed = feeds.resources.listen(
          _applyResources,
          onError: (Object _, StackTrace _) {},
        );
        _catalogFeed = feeds.catalog.listen((_) {
          if (mounted && _session == session && _desktopUpdates == updates) {
            _catalogPushes.add(null);
          }
        }, onError: (Object _, StackTrace _) {});
      }
      if (updates is NoticeFeed) {
        _noticeFeed = (updates as NoticeFeed).notices.listen((_) {
          if (mounted && _session == session && _desktopUpdates == updates) {
            _notices?.signal();
          }
        }, onError: (Object _, StackTrace _) {});
      }
      if (updates is OtherDevicesFeed) {
        _othersFeed = (updates as OtherDevicesFeed).otherDevices.listen((
          devices,
        ) {
          if (mounted && _session == session && _desktopUpdates == updates) {
            setState(
              () => _signedInToo = (token: session.token, devices: devices),
            );
          }
        }, onError: (Object _, StackTrace _) {});
      }
      if (updates is TerminalDesktopAuthFeed) {
        _terminalAuthFeed = (updates as TerminalDesktopAuthFeed)
            .terminalAuthentication
            .listen((code) {
              if (mounted &&
                  _session == session &&
                  _desktopUpdates == updates &&
                  const {
                    'pc_login_replaced',
                    'session_idle_timeout',
                    'session_reauthentication_required',
                  }.contains(code)) {
                _retireAuthentication(session, code);
              }
            });
      }
      updates.start();
    } catch (_) {
      // Events are optional: authenticated HTTP polling must remain available.
      _stopDesktopUpdates();
    }
  }

  void _stopDesktopUpdates() {
    unawaited(_terminalAuthFeed?.cancel());
    _terminalAuthFeed = null;
    _withdrawThumbnailPolicies();
    final updates = _desktopUpdates, changes = _desktopChanges;
    _desktopUpdates = null;
    _desktopChanges = null;
    final listener = _liveListener;
    _liveListener = null;
    if (updates != null && listener != null) updates.removeListener(listener);
    _liveChannel.value = false;
    final resourceFeed = _resourceFeed, catalogFeed = _catalogFeed;
    final noticeFeed = _noticeFeed, othersFeed = _othersFeed;
    _resourceFeed = _catalogFeed = _noticeFeed = null;
    _othersFeed = null;
    for (final feed in [resourceFeed, catalogFeed, noticeFeed, othersFeed]) {
      if (feed != null) {
        unawaited(Future<void>.sync(feed.cancel).catchError((Object _) {}));
      }
    }
    if (changes != null) {
      unawaited(Future<void>.sync(changes.cancel).catchError((Object _) {}));
    }
    if (updates != null) {
      unawaited(Future<void>.sync(updates.close).catchError((Object _) {}));
    }
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    _mfa.checkPrivacyIdle();
    // An unfocused but visible window (state inactive on Windows) keeps the
    // live channel: its list must follow power and Host changes by itself.
    // Set before the sign-in check: a window shown again while a sign-out
    // waits for 확인 is on screen, or the next sign-in's list never updates
    // by itself.
    _foreground = _visible(state);
    if (!_sessionAccess.check()) return;
    if (_followsList) {
      _startDesktopUpdates();
    } else {
      _stopDesktopUpdates();
    }
    if (_foreground) _readLocalDisplays();
    if (_followsList &&
        _session != null &&
        !_busy &&
        !_quietRefreshing &&
        _powerRequests.isEmpty &&
        _displayRequests.isEmpty) {
      unawaited(_refresh(quiet: true));
    }
  }

  Future<void> _changeServer(Uri origin) async {
    if (_busy || _session != null) {
      throw StateError('Sign out before changing server.');
    }
    _mfa.retire();
    // An address this app cannot use is refused here, before it is written.
    // Once the settings hold the new address, the app takes it: what follows
    // the write only assigns and closes.
    final next = _newApi(origin);
    try {
      await widget.onServerChanged?.call(origin);
    } catch (_) {
      next.close();
      rethrow;
    }
    if (!mounted) {
      next.close();
      return;
    }
    UpdateNotices.instance.configure(
      server: origin.toString(),
      currentVersion: clientProductVersion,
    );
    // Only an API that exists is closed: the previous address may have lost
    // its HTTP approval to this save, and none can be made for it now.
    final previous = _madeApi;
    setState(() {
      _origin = origin;
      _api = next;
      _error = null;
      _updated = false;
    });
    previous?.close();
  }

  @override
  void dispose() {
    _mfa.dispose();
    _sessionAccess.dispose();
    // The API that exists; leaving the app makes none.
    final closingApi = _madeApi;
    unawaited(
      const ConsoleBrowser.windows()
          .closeAll(api: closingApi)
          .whenComplete(() => closingApi?.close()),
    );
    unawaited(_thumbnailNotices?.cancel());
    _thumbnailNotices = null;
    _releaseNotices();
    _hostBatch?.dispose();
    _hostBatch = null;
    if (widget.appearance == null) _appearance.dispose();
    _stopKeeping();
    _powerRefresh?.cancel();
    _displayRead?.cancel();
    _restartRetry?.cancel();
    WidgetsBinding.instance.removeObserver(this);
    _stopDesktopUpdates();
    unawaited(_catalogPushes.close());
    _liveChannel.dispose();
    super.dispose();
  }

  Future<SignInResult> _login(
    BuildContext loginContext,
    String name,
    String password,
  ) async {
    final api = _api;
    if (_busy ||
        api == null ||
        _origin == null ||
        _sessionAccess.reason != null) {
      return SignInResult.failed;
    }
    _mfa.retire();
    final revision = ++_authenticationRevision;
    setState(() {
      _busy = true;
      _error = null;
      _updated = false;
    });
    try {
      final origin = _origin;
      bool current() =>
          mounted &&
          loginContext.mounted &&
          _api == api &&
          _origin == origin &&
          revision == _authenticationRevision;
      // All old close requests finish before this owner can open children.
      await _authenticationRetirement;
      if (!loginContext.mounted || !current()) return SignInResult.failed;
      BrokerSession? session;
      try {
        session = await confirmManualLogin(
          loginContext,
          api: api,
          current: current,
          attempt: () => api is InteractiveLoginBrokerApi
              ? (api as InteractiveLoginBrokerApi).loginInteractively(
                  name.trim(),
                  password,
                )
              : api.login(name.trim(), password),
        );
      } on MfaRequiredException catch (required) {
        if (!mounted || !loginContext.mounted || !current()) {
          required.challenge.forget();
          return SignInResult.failed;
        }
        session = await showMfaLogin(
          loginContext,
          api: api,
          challenge: required.challenge,
          current: current,
        );
      }
      if (session == null) return SignInResult.failed;
      if (!current()) {
        await api.logout(session.token);
        return SignInResult.failed;
      }
      await _enter(api, session);
      return _session == session ? SignInResult.success : SignInResult.failed;
    } on BrokerException catch (error) {
      if (mounted && revision == _authenticationRevision) {
        setState(
          () => _error = pcLoginTerminalCode(error.code, error.status) == null
              ? error.message
              : pcLoginTerminalMessage(error.code),
        );
      }
      return error.code == 'password_change_required'
          ? SignInResult.passwordChangeRequired
          : error.code == 'invalid_credentials' && !error.accountDisabled
          ? SignInResult.rejected
          : error.code == 'network_error' || error.serverRestarting
          ? SignInResult.unreachable
          : SignInResult.failed;
    } catch (_) {
      if (mounted && revision == _authenticationRevision) {
        setState(() => _error = l10n.couldntGetResponseFromServer);
      }
      return SignInResult.unreachable;
    } finally {
      if (mounted && revision == _authenticationRevision) {
        setState(() => _busy = false);
      }
    }
  }

  /// Signed in: the desktop list, and what keeps the sign-in alive.
  Future<void> _enter(BrokerApi api, BrokerSession session) async {
    _invalidateListReads(resetSession: true);
    _session = session;
    _bindThumbnails(session);
    _keepAlive(session);
    await _refresh();
    if (_session == session) _startDesktopUpdates();
    // After the list read: that request started this token's diagnostics.
    if (_session == session) _reportInputMethods(api, session.token);
  }

  /// The first start after the app's own update, which closed it under a
  /// person who was signed in: signs in once with the remembered password, as
  /// [_silentLogin] does while the app runs. It says that it is automatic, so
  /// the server refuses it after a sign-out for want of input or from
  /// elsewhere, and beside another sign-in. Nobody asked for it: anything but
  /// a session leaves the sign-in screen as it is, without a word, and so does
  /// a person who has begun to use that screen ([untouched]).
  Future<bool> _signInAfterUpdate(
    RememberedLogin remembered,
    bool Function() untouched,
  ) async {
    final api = _api, origin = _origin, own = widget.ownSignIn;
    final password = remembered.password;
    if (!_updated) return false;
    _updated = false;
    if (api == null || origin == null || own == null || password == null) {
      return false;
    }
    final memory = widget.loginMemory, revision = _authenticationRevision;
    bool current() =>
        mounted &&
        _session == null &&
        _api == api &&
        _origin == origin &&
        _authenticationRevision == revision;
    // Signed out before the update, by hand or not: it stays that way.
    if (!await own.open(origin, remembered.username)) return false;
    if (!current() || !untouched()) return false;
    final BrokerSession session;
    try {
      session = await api.login(remembered.username, password);
    } on MfaRequiredException catch (required) {
      required.challenge.forget();
      return false;
    } on BrokerException catch (error) {
      if (_passwordRefused(error) && !error.accountDisabled) {
        await _forgetRefused(memory, origin, remembered, current);
      }
      return false;
    } catch (_) {
      return false;
    }
    if (!current() || !untouched()) {
      try {
        await api.logout(session.token);
        _signInEnded(origin, session);
      } catch (_) {}
      return false;
    }
    await _enter(api, session);
    if (_session != session) return false;
    _recordRenewal(2, true, token: session.token);
    return true;
  }

  static bool _passwordRefused(BrokerException error) =>
      error.code == 'invalid_credentials' ||
      error.code == 'credentials_change_required';

  /// Erases only the exact credential the server refused, and only for its
  /// still-current owner. A newer login or queued save can replace it while
  /// the POST waits.
  Future<void> _forgetRefused(
    LoginMemory memory,
    Uri origin,
    RememberedLogin refused,
    bool Function() current,
  ) async {
    try {
      if (memory is ConditionalLoginMemory) {
        await (memory as ConditionalLoginMemory).forgetPasswordIfMatches(
          origin,
          refused,
          current: current,
        );
      } else {
        final latest = await memory.load(origin);
        if (current() &&
            latest.username == refused.username &&
            latest.password == refused.password) {
          await memory.forgetPassword(origin);
        }
      }
    } catch (_) {}
  }

  /// The server has ended [session] while the app goes on: the start after a
  /// later update must not sign in again by itself.
  void _signInEnded(Uri? origin, BrokerSession session) {
    final own = widget.ownSignIn, at = session.sessionAccess?.serverTime;
    if (own == null || origin == null || at == null) return;
    unawaited(own.forget(origin, session.username, at));
  }

  /// IME observations of the sign-in screen's ID field that no sign-in has
  /// uploaded yet, oldest first (input_method_state.dart). They are saved as
  /// they are made: when Korean cannot be typed the app is restarted, and the
  /// next run's sign-in uploads what that run saw.
  final _inputMethods = <InputMethodObservation>[];
  bool _inputMethodsLoaded = false;
  Future<void> _inputMethodWork = Future<void>.value();

  /// One at a time, in order; a failed read or write only loses the saved copy.
  void _queueInputMethods(
    Future<void> Function(InputMethodObservationStore? store) work,
  ) {
    final memory = _launcherMemory;
    final store = memory is InputMethodObservationStore
        ? memory as InputMethodObservationStore
        : null;
    _inputMethodWork = _inputMethodWork.then((_) async {
      if (!_inputMethodsLoaded) {
        _inputMethodsLoaded = true;
        final saved = await store?.loadInputMethodObservations();
        _inputMethods.insertAll(0, saved ?? const []);
      }
      await work(store);
    }).catchError((Object _) {});
  }

  void _observedInputMethod(int bits) {
    final seen = InputMethodObservation(bits, DateTime.now());
    _queueInputMethods((store) async {
      if (_inputMethods.length >= InputMethodObservation.kept) {
        _inputMethods.removeLast();
      }
      _inputMethods.add(seen);
      await store?.saveInputMethodObservations(_inputMethods);
    });
  }

  /// Hands every waiting observation to the diagnostics of [token], each as
  /// its own row, and forgets what was taken.
  void _reportInputMethods(BrokerApi api, String token) {
    if (api is! InputMethodDiagnosticsBrokerApi) return;
    final diagnostics = api as InputMethodDiagnosticsBrokerApi;
    _queueInputMethods((store) async {
      var taken = false;
      while (_inputMethods.isNotEmpty &&
          diagnostics.recordInputMethodState(
            token,
            _inputMethods.first.bits,
            _inputMethods.first.time,
          )) {
        _inputMethods.removeAt(0);
        taken = true;
      }
      if (taken) await store?.saveInputMethodObservations(_inputMethods);
    });
  }

  /// 첫 로그인 비밀번호: the new password of an account an administrator set
  /// the password of. The sign-in screen signs in with it afterwards.
  Future<void> _setInitialPassword(
    String name,
    String password,
    String newPassword,
    String confirmation,
  ) async {
    final api = _api;
    if (api is! InitialPasswordBrokerApi) {
      throw const BrokerException('password_change_required', 428);
    }
    await (api as InitialPasswordBrokerApi).setInitialPassword(
      name.trim(),
      password,
      newPassword,
      confirmation,
    );
  }

  SessionRenewer? _renewer;
  bool _recovering = false;

  void _stopKeeping() {
    _expiry?.cancel();
    _expiry = null;
    _renewer?.stop();
  }

  /// Keeps [session] alive: renews the same token before it expires, and only
  /// when that cannot work signs in again silently (see [_onLapse]).
  void _keepAlive(BrokerSession session) {
    _stopKeeping();
    final api = _api;
    final owner = SessionWindows.newAuthenticationOwner();
    _authenticationOwner = owner;
    _sessionAccess.start(
      session.sessionAccess,
      owner: owner,
      record: () async {
        if (_session != session ||
            _api != api ||
            api is! SessionActivityBrokerApi) {
          throw const BrokerException('session_expired', 401);
        }
        return (api as SessionActivityBrokerApi).recordHumanActivity(
          session.token,
        );
      },
      setIdle: api is SessionActivityBrokerApi
          ? (enabled) {
              if (_session != session || _api != api) {
                throw const BrokerException('session_expired', 401);
              }
              return (api as SessionActivityBrokerApi).setIdleEnabled(
                session.token,
                enabled,
              );
            }
          : null,
      onPolicy: (policy) async {
        if (_session != session || _authenticationOwner != owner) {
          throw const BrokerException('session_expired', 401);
        }
        if (_detachedWindows) {
          await _authenticationReady();
          await SessionWindows.broadcastDeadline(owner, policy);
        }
      },
      onTerminal: (code) => _retireAuthentication(session, code),
    );
    if (_detachedWindows) {
      SessionWindows.observeAuthentication(
        owner,
        human: _sessionAccess.human,
        idleOff: () => unawaited(_sessionAccess.setIdleEnabled(false)),
        terminal: (code) => _retireAuthentication(session, code),
      );
      // A stream window of this sign-in asks for its VM's Console (Windows
      // signed out or locked).
      SessionWindows.bindConsoleRequests(_consoleFromSessionWindow);
      _authenticationBound = SessionWindows.bindAuthentication(
        owner,
        session.sessionAccess,
      );
      // The open boundary awaits this same future; no unhandled late error.
      unawaited(_authenticationBound.catchError((Object _) {}));
    }
    _renewer = SessionRenewer(
      lead: widget.sessionRenewalLead,
      retry: widget.sessionRetryDelay,
      clock: widget.clock,
      renew: _renewCurrent,
      onRenewed: (next) {
        final current = _session;
        if (current == null || current != session) return;
        // Same token, later expiry: `_session == session` checks stay valid.
        _session = current.withExpiry(next);
        _recordRenewal(1, true);
      },
      onLapse: _onLapse,
    )..start(session.expiresAt);
  }

  Future<DateTime> _renewCurrent() {
    final api = _api, session = _session;
    if (session == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! SessionRenewalBrokerApi) {
      throw const BrokerException('renew_unsupported', 404);
    }
    return (api as SessionRenewalBrokerApi).renewSession(session.token);
  }

  void _recordRenewal(int stage, bool ok, {String? code, String? token}) {
    final api = _api, bound = token ?? _session?.token;
    if (api is SessionRenewalBrokerApi && bound != null) {
      (api as SessionRenewalBrokerApi).recordSessionRenewal(
        bound,
        stage: stage,
        ok: ok,
        code: code,
      );
    }
  }

  void _onLapse(RenewalLapse reason) {
    final session = _session;
    if (session == null) return;
    if (reason == RenewalLapse.replaced ||
        reason == RenewalLapse.idle ||
        reason == RenewalLapse.rejected) {
      _retireAuthentication(
        session,
        _renewer?.terminalCode ??
            (reason == RenewalLapse.rejected
                ? 'session_expired'
                : reason == RenewalLapse.idle
                ? 'session_idle_timeout'
                : 'pc_login_replaced'),
      );
      return;
    }
    _recordRenewal(
      1,
      false,
      code: switch (reason) {
        RenewalLapse.unsupported => 'request_failed',
        RenewalLapse.unreachable => 'network_error',
        _ => 'session_expired',
      },
    );
    unawaited(_sessionLost(session, renewFirst: false, early: true));
  }

  /// A 401 (or a renewal that cannot work). The token itself is gone or about
  /// to be, so: try renewal once (a skewed clock can say "expired" early),
  /// then sign in again with the remembered password. Only when neither is
  /// possible the sign-in screen appears.
  void _expired([BrokerException? error]) {
    final session = _session;
    if (session == null) return;
    if (error != null &&
        (pcLoginTerminalCode(error.code, error.status) != null ||
            (error.status == 401 &&
                const {
                  'session_expired',
                  'authentication_required',
                }.contains(error.code)))) {
      _retireAuthentication(session, error.code);
      return;
    }
    unawaited(_sessionLost(session, renewFirst: true, early: false));
  }

  Future<void> _sessionLost(
    BrokerSession session, {
    required bool renewFirst,
    required bool early,
  }) async {
    if (_recovering || !mounted || _session != session) return;
    _withdrawThumbnailPolicies();
    _recovering = true;
    try {
      if (renewFirst && _renewer != null) {
        if (await _renewer!.renewNow()) {
          _recovering = false;
          if (mounted && _session == session) {
            unawaited(_refresh(quiet: true, force: true));
          }
          return;
        }
        if (!mounted || _session != session) return;
      }
      if (session.sessionAccess != null) {
        // Negotiated owners renew the same bearer only. Absolute expiry and
        // terminal retirement must never turn into remembered-password login.
        final left = session.expiresAt.difference(widget.clock());
        if (left > Duration.zero) {
          _expiry?.cancel();
          _expiry = Timer(left, () {
            if (mounted && _session == session) {
              _retireAuthentication(session, 'session_expired');
            }
          });
        } else {
          _retireAuthentication(session, 'session_expired');
        }
        return;
      }
      for (var attempt = 0; ; attempt++) {
        final result = await _silentLogin(session);
        if (!mounted || _session != session) return;
        if (result == _Silent.signedIn) return;
        final stillValid = session.expiresAt.isAfter(widget.clock());
        if (result == _Silent.unreachable &&
            attempt < 7 &&
            (stillValid || attempt < 3)) {
          await Future<void>.delayed(widget.sessionRetryDelay);
          if (!mounted || _session != session) return;
          continue;
        }
        if (early && stillValid && result == _Silent.noPassword) {
          // Nothing to sign in with: the working session is left alone until
          // its real expiry (open streams are not cut earlier).
          _expiry?.cancel();
          _expiry = Timer(
            session.expiresAt.difference(widget.clock()),
            () => _showExpired(),
          );
          return;
        }
        break;
      }
      _showExpired();
    } finally {
      _recovering = false;
    }
  }

  Future<_Silent> _silentLogin(BrokerSession session) async {
    if (_mfa.blocked) { return _Silent.noPassword; }
    final api = _api, origin = _origin;
    if (api == null || origin == null) return _Silent.noPassword;
    final memory = widget.loginMemory, revision = _authenticationRevision;
    bool owns(BrokerSession owner) =>
        mounted &&
        _api == api &&
        _origin == origin &&
        _authenticationRevision == revision &&
        _session == owner &&
        identical(widget.loginMemory, memory);
    if (!owns(session)) return _Silent.noPassword;
    final RememberedLogin remembered;
    try {
      remembered = await memory.load(origin);
    } catch (_) {
      return _Silent.noPassword;
    }
    final password = remembered.password;
    if (password == null ||
        password.isEmpty ||
        remembered.username.toLowerCase() != session.username.toLowerCase()) {
      return _Silent.noPassword;
    }
    if (!owns(session)) return _Silent.noPassword;
    final BrokerSession next;
    try {
      if (_mfa.blocked) { return _Silent.noPassword; }
      _mfa.retire();
      next = await api.login(remembered.username, password);
    } on MfaRequiredException catch (required) {
      required.challenge.forget();
      if (!owns(session)) return _Silent.noPassword;
      _recordRenewal(
        2,
        false,
        code: 'authentication_required',
        token: session.token,
      );
      return _Silent.noPassword;
    } on BrokerException catch (error) {
      if (!owns(session)) return _Silent.noPassword;
      if (pcLoginTerminalCode(error.code, error.status) != null) {
        _retireAuthentication(session, error.code);
        return _Silent.noPassword;
      }
      final rejected = _passwordRefused(error);
      _recordRenewal(
        2,
        false,
        code: rejected ? 'authentication_required' : 'network_error',
        token: session.token,
      );
      if (rejected) {
        await _forgetRefused(memory, origin, remembered, () => owns(session));
        return _Silent.rejected;
      }
      return _Silent.unreachable;
    } catch (_) {
      if (!owns(session)) return _Silent.noPassword;
      _recordRenewal(2, false, code: 'network_error', token: session.token);
      return _Silent.unreachable;
    }
    if (!owns(session)) {
      unawaited(api.logout(next.token).catchError((Object _) {}));
      return _Silent.noPassword;
    }
    if (next.accountId != session.accountId) {
      unawaited(api.logout(next.token).catchError((Object _) {}));
      return _Silent.rejected;
    }
    _stopDesktopUpdates();
    _session = next;
    _bindThumbnails(next);
    _keepAlive(next);
    _startDesktopUpdates();
    await _refresh(quiet: true, force: true);
    if (!owns(next)) return _Silent.noPassword;
    _recordRenewal(2, true, token: next.token);
    return _Silent.signedIn;
  }

  void _retireAuthentication(BrokerSession owner, String code) {
    _mfa.sessionRetired(owner.token, code);
    if (!mounted || _session != owner) return;
    final api = _api;
    final detached = _detachedWindows;
    final windowOwner = _authenticationOwner;
    final origin = _origin;
    final tray = _tray;
    if (tray != null) {
      unawaited(
        tray
            .balloon(l10n.youWereSignedOutMultitap)
            .catchError((Object _) => false),
      );
    }
    _sessionAccess.retire(code);
    final hiddenNative = detached && windowOwner != null
        ? SessionWindows.hideAuthentication(windowOwner)
        : Future<void>.value();
    final hiddenConsoles = const ConsoleBrowser.windows().hideAll(
      api: api,
      token: owner.token,
    );
    unawaited(hiddenNative.catchError((Object _) {}));
    unawaited(hiddenConsoles.catchError((Object _) {}));
    final retirementRevision = ++_authenticationRevision;
    _hostBatch?.invalidate();
    _stopDesktopUpdates();
    _stopKeeping();
    _invalidateListReads(resetSession: true);
    setState(() {
      _session = null;
      _releaseThumbnails(delete: false);
      _desktops = [];
      _powerRequests.clear();
      _powerStarted = const {};
      _displayRequests.clear();
      _busy = false;
      _error = pcLoginTerminalMessage(code);
    });
    // Exact retired bearer only. Offline failure never restores it locally.
    if (api != null) {
      unawaited(
        api
            .logout(owner.token)
            .timeout(const Duration(seconds: 5))
            .then(
              (_) => _signInEnded(origin, owner),
              onError: (Object error) {
                if (error is BrokerException && error.status == 401) {
                  _signInEnded(origin, owner);
                }
              },
            ),
      );
    }
    // A retry only re-observes this retired owner. It never signs in, repeats
    // logout or replays an old clipboard/file operation.
    final recoveryOwner = Object();
    var attempt = 0;
    bool current() =>
        mounted &&
        _session == null &&
        _api == api &&
        _origin == origin &&
        _authenticationOwner == windowOwner &&
        _authenticationRevision == retirementRevision;
    Future<void> observe({required bool initial}) async {
      if (!current()) return;
      final observedAttempt = ++attempt;
      final outcome = await observeSessionRetirement(
        routes: _sessionAccess.closeRoutes,
        nativeHide: () async {
          if (initial) {
            await hiddenNative;
          } else if (detached) {
            if (windowOwner == null) {
              throw StateError('missing_authentication_owner');
            }
            await SessionWindows.hideAuthentication(windowOwner);
          }
        },
        consoleHide: () => initial
            ? hiddenConsoles
            : const ConsoleBrowser.windows().hideAll(
                api: api,
                token: owner.token,
              ),
        native: () async {
          if (detached) {
            if (windowOwner == null) {
              throw StateError('missing_authentication_owner');
            }
            await SessionWindows.retireAuthentication(windowOwner);
          }
        },
        consoles: () async {
          return const ConsoleBrowser.windows().closeAllVerified(
            api: api,
            token: owner.token,
          );
        },
      );
      if (current() && observedAttempt == attempt) {
        _sessionAccess.finishRetirement(
          verified: outcome.verified,
          outcome: outcome,
          recoveryOwner: recoveryOwner,
        );
      }
    }

    _sessionAccess.bindRetirementRecovery(recoveryOwner, () {
      if (!current()) return Future<void>.value();
      final work = observe(initial: false);
      _authenticationRetirement = work;
      return work;
    });
    // Invoke exact-owner close immediately. Manual login also waits for each
    // later recovery observation before it can open a successor child.
    _authenticationRetirement = observe(initial: true);
  }

  /// An exhausted local lifetime uses the same reason/cleanup boundary.
  /// Explicit logout has already obtained its own confirmation.
  void _showExpired({bool acknowledge = true}) {
    final current = _session;
    if (acknowledge && current != null) {
      _retireAuthentication(current, 'session_expired');
      return;
    }
    _sessionAccess.stop();
    unawaited(
      const ConsoleBrowser.windows().closeAll(
        api: _api,
        token: _session?.token,
      ),
    );
    // Resting in the tray: a balloon is the only way to learn that signing in
    // again is needed (the native side shows it only while the window is
    // hidden; a click on it brings the window back).
    final tray = _tray;
    if (tray != null) {
      unawaited(
        tray.balloon(TrayNotices.signInLapsed).catchError((Object _) => false),
      );
    }
    _stopDesktopUpdates();
    _invalidateListReads(resetSession: true);
    _stopKeeping();
    if (mounted) {
      setState(() {
        _session = null;
        _releaseThumbnails(delete: false);
        _busy = false;
        _powerRequests.clear();
        _powerStarted = const {};
        _displayRequests.clear();
        _desktops = [];
        _error = l10n.signHasExpiredSignAgain;
      });
    }
  }

  DesktopMachine _toMachine(BrokerDesktop desktop) => machineFromBroker(
    desktop,
    powerPending: _powerRequests.containsKey(desktop.id),
    displayPending: _displayRequests.contains(desktop.id),
    canForceStop: _powerRequests.containsKey(desktop.id)
        ? _powerCanStop[desktop.id] ?? false
        : null,
  );

  /// [again]: the retry of a read that met a server restart. [check]: a read
  /// the launcher starts by itself (자세히, a wait for cleanup or for a
  /// Console to end). It shows as one the user pressed does, but nobody asked
  /// for the list again: a failure keeps the list, as a quiet read's does.
  Future<void> _refresh({
    bool quiet = false,
    bool force = false,
    bool again = false,
    bool check = false,
  }) async {
    final session = _session;
    // The server may have ended a sign-in whose password change is out, and
    // a refused read would end it as some other sign-out. Its answer decides.
    if (session == null || _changingPassword == session) return;
    if (force) _invalidateListReads();
    if (quiet && _quietRefreshing) return;
    if (quiet &&
        !force &&
        !again &&
        _quietRetryAt?.isAfter(widget.clock()) == true) {
      return;
    }
    // A refresh the user pressed waits through a restart afresh.
    if (!quiet) _restartWait.reset();
    _restartRetry?.cancel();
    Duration? restartWait;
    final request = ++_listSequence;
    final assignedRead = ++_assignedReadSequence;
    if (quiet) {
      _quietRefreshOwner = request;
    } else {
      _quietRefreshOwner = null;
      _manualRefreshOwner = request;
    }
    final revision = _desktopRevision;
    final thumbnailObservation = _thumbnailObservationRevision;
    var succeeded = false;
    if (mounted && !quiet) {
      setState(() {
        _busy = true;
        _error = null;
        _signOutError = null;
      });
    }
    try {
      final list = await readDesktopList(_api!, session.token);
      final result = list.desktops;
      if (mounted && _session == session && _listSequence == request) {
        setState(() {
          _groups = list.groups;
          _groupsOf = session;
          _desktops = _keepNewerResources(result.map(_toMachine).toList());
          if (thumbnailObservation == _thumbnailObservationRevision) {
            _applyThumbnailPolicies(_desktops);
          }
          _listGeneration++;
          if (!quiet || _error == _listFailure) _error = null;
          _listFailure = null;
          _appliedDesktopRevision = revision;
          _quietRetryAt = null;
          _quietFailures = 0;
          _restartWait.reset();
          _restartShown = false;
          succeeded = true;
        });
        _hostBatch?.publish(_desktops, assignedRead);
      }
    } on BrokerException catch (error) {
      if (mounted && _session == session) {
        if (error.status == 401 ||
            pcLoginTerminalCode(error.code, error.status) != null) {
          _withdrawThumbnailPolicies();
          _expired(error);
        } else if (_listSequence == request) {
          _withdrawThumbnailPolicies();
          restartWait = _restartWait.next(error);
          setState(() {
            if (restartWait != null) {
              // No error while the server restarts: the list stays, and a
              // refresh the user pressed says why it waits.
              if (!quiet) _restartShown = true;
            } else {
              _restartShown = false;
              if (!quiet || _error == null || _error == _listFailure) {
                _error = error.message;
              }
              _listFailure = error.message;
            }
            _desktops = quiet || check || restartWait != null
                ? [
                    for (final vm in _desktops)
                      vm.withResources(vm.resources.asStale()),
                  ]
                : [];
          });
        }
      }
    } catch (_) {
      if (mounted && _session == session && _listSequence == request) {
        _withdrawThumbnailPolicies();
        setState(() {
          _restartShown = false;
          if (!quiet || _error == null || _error == _listFailure) {
            _error = desktopListFailureText;
          }
          _listFailure = desktopListFailureText;
          _desktops = quiet || check
              ? [
                  for (final vm in _desktops)
                    vm.withResources(vm.resources.asStale()),
                ]
              : [];
        });
      }
    } finally {
      if (!succeeded &&
          mounted &&
          _session == session &&
          _listSequence == request) {
        final wait = restartWait;
        if (wait != null) {
          _quietRetryAt = widget.clock().add(wait);
          _restartRetry = Timer(wait, () {
            if (mounted && _session == session) {
              unawaited(_refresh(quiet: true, again: true));
            }
          });
        } else {
          const delays = [2, 4, 8, 15];
          final index = _quietFailures < delays.length
              ? _quietFailures
              : delays.length - 1;
          _quietFailures++;
          _quietRetryAt = widget.clock().add(Duration(seconds: delays[index]));
        }
      }
      if (_quietRefreshOwner == request) _quietRefreshOwner = null;
      if (!quiet && _manualRefreshOwner == request) {
        _manualRefreshOwner = null;
        if (mounted && _session == session) setState(() => _busy = false);
      }
      if (succeeded &&
          mounted &&
          _session == session &&
          _followsList &&
          !_busy &&
          !_quietRefreshing &&
          _powerRequests.isEmpty &&
          _displayRequests.isEmpty &&
          _desktopRevision != _appliedDesktopRevision) {
        scheduleMicrotask(() {
          if (mounted &&
              _session == session &&
              _followsList &&
              !_busy &&
              !_quietRefreshing &&
              _powerRequests.isEmpty &&
              _displayRequests.isEmpty) {
            unawaited(_refresh(quiet: true));
          }
        });
      }
    }
  }

  /// A sign-out that did not happen. Its own line, never the list's error:
  /// 다시 시도 there signs out again instead of reloading the list.
  String? _signOutError;

  /// [_busy] is the sign-out (closing the remote windows, then the server's
  /// answer), not a list read: the launcher says which.
  bool _signingOut = false;

  /// 완전 종료 (the account menu, the sign-in screen, the tray menu) and the
  /// app's own update end the sign-in at the server too, as on Android: left
  /// alive there, the next sign-in on this PC would ask to sign out "another
  /// place", and the history would say it was replaced. Remote windows close
  /// through their own cleanup first, as for 로그아웃, so none of them ends
  /// as signed out. A server that does not answer within
  /// [exitSignOutLimit] does not keep the program open.
  Future<void> _endSignInBeforeExit({bool windowsEnding = false}) async {
    final session = _session, api = _api;
    if (session == null || api == null) return;
    _mfa.retire();
    await endSignInBeforeExit(
      closeWindows: _detachedWindows
          ? () => SessionWindows.closeAll('application_close')
          : null,
      signOut: () => api.logout(session.token),
      windowsEnding: windowsEnding,
    );
  }

  Future<void> _logout() async {
    _mfa.retire();
    if (_previewOpen) {
      setState(() {
        _previewOpen = false;
        _error = null;
      });
      return;
    }
    final session = _session;
    if (session == null || _busy) return;
    setState(() {
      _busy = true;
      _signingOut = true;
      _error = null;
      _signOutError = null;
    });
    var cleared = false;
    try {
      // Resolves only after the windows closed and their last pictures were
      // written, so the deletion below cannot race a final write.
      if (_detachedWindows) await SessionWindows.closeAll('logout');
      await const ConsoleBrowser.windows().closeAll(
        api: _api,
        token: session.token,
      );
      await _api!.logout(session.token);
      if (!mounted || _session != session) return;
      _signInEnded(_origin, session);
      _sessionAccess.stop();
      final owner = _authenticationOwner;
      if (_detachedWindows && owner != null) {
        unawaited(
          SessionWindows.hideAuthentication(owner).catchError((Object _) {}),
        );
      }
      _stopDesktopUpdates();
      _invalidateListReads(resetSession: true);
      _stopKeeping();
      if (mounted) {
        setState(() {
          _session = null;
          _releaseThumbnails(delete: true);
          _powerRequests.clear();
          _powerStarted = const {};
          _displayRequests.clear();
          _desktops = [];
        });
        cleared = true;
      }
    } on BrokerException catch (error) {
      if (!mounted || _session != session) return;
      if (error.status == 401) {
        // Signed out already on the server; the user still asked to leave.
        _signInEnded(_origin, session);
        final store = widget.thumbnails, key = _thumbnailKey;
        _showExpired(acknowledge: false);
        if (store != null && key != null) {
          unawaited(store.forget(key).catchError((Object _) {}));
        }
      } else if (mounted) {
        setState(() => _signOutError = l10n.couldntSignOutCheckNetwork);
      }
    } catch (_) {
      if (mounted && _session == session) {
        setState(() => _signOutError = l10n.couldntCloseRemoteWindowClose);
      }
    } finally {
      _signingOut = false;
      if (mounted && (_session == session || (cleared && _session == null))) {
        setState(() => _busy = false);
      } else if (mounted) {
        setState(() {});
      }
    }
  }

  bool get _canManageMfa => _api is MfaAccountBrokerApi && _origin?.scheme == 'https' &&
      (_api as MfaAccountBrokerApi).origin == _origin &&
      _session?.accountId != null && RegExp(r'^[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}$').hasMatch(_session!.accountId!) &&
      validAuthenticationOwner(_authenticationOwner);

  Future<void> _manageMfa(BuildContext dialogContext) async {
    final api = _api, session = _session, origin = _origin, actor = _authenticationOwner;
    if (!_canManageMfa || api is! MfaAccountBrokerApi || session == null || origin == null || actor == null) { return; }
    final managementApi = api as MfaAccountBrokerApi;
    bool held() => mounted && _api == api && _origin == origin && _session == session && _authenticationOwner == actor;
    final controller = _mfa.begin(api: managementApi, token: session.token, accountId: session.accountId!, username: session.username, actor: actor,
      currentPresentation: () => mounted && _api == api && _origin == origin,
      currentAuthentication: () => held() && _sessionAccess.check(),
      onCommitted: (_) { if (held()) { _retireAuthentication(session, 'session_reauthentication_required'); } },
      onAuthenticationRejected: (reason) { if (held()) { _retireAuthentication(session, reason); } });
    if (controller == null) { return; }
    try {
      await showDialog<void>(context: dialogContext, barrierDismissible: false,
        builder: (routeContext) => MfaAccountDialog(controller: controller, onClose: () => Navigator.of(routeContext).pop()));
    } finally { _mfa.finished(controller); }
  }

  Future<void> _changePassword(
    String current,
    String password,
    String confirmation,
  ) async {
    final session = _session;
    final origin = _origin;
    if (session == null || origin == null) {
      throw const BrokerException('session_expired', 401);
    }
    // On commit the server ends every sign-in of the account and closes
    // this one's live channel a moment later, maybe before its answer
    // arrives. Read as a sign-out, that close would keep the old password
    // and never say it changed. The channel stays down and no list is read
    // while the request is out; the channel comes back if it fails.
    _changingPassword = session;
    _stopDesktopUpdates();
    try {
      await _api!.changePassword(
        session.token,
        current,
        password,
        confirmation,
      );
    } catch (_) {
      if (_changingPassword == session) _changingPassword = null;
      if (mounted && _session == session) _startDesktopUpdates();
      rethrow;
    }
    if (_changingPassword == session) _changingPassword = null;
    // The remembered password is the old one now, whatever happened
    // meanwhile. A sign-in made since keeps what it saved. A store that
    // fails changes nothing more: the server ended the sign-ins anyway.
    Future<void>? forgotten;
    if (mounted &&
        _origin == origin &&
        (_session == session || _session == null)) {
      final memory = widget.loginMemory;
      forgotten = Future<void>.sync(
        () => memory.forgetPassword(origin),
      ).catchError((Object _) {});
    }
    if (!mounted || _session != session) return;
    // The sign-in ends here: its idle sign-out must not fire on the sign-in
    // screen afterwards.
    _sessionAccess.stop();
    _retireWindows();
    _stopDesktopUpdates();
    await forgotten;
    if (!mounted || _session != session) return;
    _invalidateListReads(resetSession: true);
    _stopKeeping();
    setState(() {
      _session = null;
      _releaseThumbnails(delete: false);
      _powerRequests.clear();
      _powerStarted = const {};
      _displayRequests.clear();
      _desktops = [];
      _error = l10n.passwordWasChangedSignAgain;
    });
  }

  void _checkConnection(BrokerConnection connection, BrokerSession session) {
    if (!mounted || _session != session) {
      unawaited(connection.release().catchError((Object _) {}));
      throw const BrokerException('session_expired', 401);
    }
  }

  /// Streams opened in this window report statistics like a remote window.
  RemoteSession _remoteSession(
    BrokerConnection connection,
    String token,
    String desktopId,
  ) {
    final api = _api;
    return RemoteSession(
      connection: connection,
      token: token,
      statsSink: api is HttpBrokerApi
          ? (values) => api.recordStreamStats(
              values,
              sessionId: connection.sessionId,
              desktopId: desktopId,
            )
          : null,
      stallSink: api is HttpBrokerApi
          ? (values) => api.recordStreamStall(
              values,
              sessionId: connection.sessionId,
              desktopId: desktopId,
            )
          : null,
    );
  }

  /// The desktop's Host runs on the PC this app runs on (same_pc.dart): no
  /// window, preparation or connection request starts for it.
  void _refuseSamePc(String desktopId) {
    if (_desktops.any((m) => m.id == desktopId && m.samePc)) {
      throw const BrokerException('same_pc');
    }
  }

  Future<RemoteSession> _connect(
    String desktopId, {
    StreamOptions options = const StreamOptions(),
  }) async {
    final session = _session;
    if (session == null) throw const BrokerException('session_expired', 401);
    _refuseSamePc(desktopId);
    if (_displayRequests.contains(desktopId) ||
        _desktops.any((m) => m.id == desktopId && m.display.busy)) {
      throw const BrokerException('display_busy');
    }
    final connection = await _api!.connect(
      session.token,
      desktopId,
      options: options,
    );
    _checkConnection(connection, session);
    return _remoteSession(connection, session.token, desktopId);
  }

  Future<void> _confirmStreamTakeover(
    String desktopId,
    StreamTakeoverOffer offer,
    bool Function() authorized,
  ) async {
    final session = _session, api = _api, origin = _origin;
    final revision = _authenticationRevision;
    bool current() =>
        mounted &&
        session != null &&
        _session == session &&
        _api == api &&
        _origin == origin &&
        _authenticationRevision == revision &&
        authorized() &&
        _desktops.any((machine) => machine.id == desktopId);
    if (!current()) throw const BrokerException('operation_cancelled');
    if (api is! ConfirmedTakeoverBrokerApi || offer.desktopId != desktopId) {
      throw const BrokerException('invalid_takeover_context');
    }
    final released = await (api as ConfirmedTakeoverBrokerApi).confirmTakeover(
      session!.token,
      desktopId,
      offer,
    );
    if (!current()) throw const BrokerException('operation_cancelled');
    if (!released) throw const BrokerException('invalid_response');
  }

  /// A PC's power state for the question before its 종료. The list stands
  /// still while a power request or a change of monitors runs, and may be
  /// behind what the server has told since: another PC that could have
  /// started this one may be off by now. It is read anew then.
  Future<PcPowerState?> _pcPowerNow(String desktopId) async {
    PcPowerState? shown() =>
        _desktops.where((m) => m.id == desktopId).firstOrNull?.pcPower;
    final session = _session, api = _api;
    if (session == null ||
        api == null ||
        (_powerRequests.isEmpty &&
            _displayRequests.isEmpty &&
            _desktopRevision == _appliedDesktopRevision)) {
      return shown();
    }
    try {
      final values = await api
          .desktops(session.token)
          .timeout(const Duration(seconds: 3));
      return values.where((v) => v.id == desktopId).firstOrNull?.pcPower ??
          shown();
    } catch (_) {
      // What the person agrees to is asked of the same server next, which
      // then says by itself what is wrong.
      return shown();
    }
  }

  Future<DesktopMachine> _readStreamDesktop(String desktopId) async {
    final session = _session, api = _api, origin = _origin;
    final revision = _authenticationRevision;
    bool current() =>
        mounted &&
        session != null &&
        _session == session &&
        _api == api &&
        _origin == origin &&
        _authenticationRevision == revision;
    if (!current()) throw const BrokerException('operation_cancelled');
    final values = await api!.desktops(session!.token);
    if (!current()) throw const BrokerException('operation_cancelled');
    final matches = values.where((value) => value.id == desktopId);
    if (matches.length != 1) {
      throw const BrokerException('desktop_not_found', 404);
    }
    final fresh = machineFromBroker(matches.single);
    if (fresh.kind == MachineKind.pc && !fresh.localPcApproved) {
      throw const BrokerException('desktop_not_found', 404);
    }
    if (fresh.samePc) throw const BrokerException('same_pc');
    return fresh;
  }

  Future<void> _checkStreamTakeover(String desktopId) async {
    final session = _session, api = _api, origin = _origin;
    final revision = _authenticationRevision;
    bool current() =>
        mounted &&
        session != null &&
        _session == session &&
        _api == api &&
        _origin == origin &&
        _authenticationRevision == revision &&
        _desktops.any((machine) => machine.id == desktopId);
    if (!current()) throw const BrokerException('operation_cancelled');
    _refuseSamePc(desktopId);
    if (api is! StreamTakeoverPreflightBrokerApi) return;
    await (api as StreamTakeoverPreflightBrokerApi).checkStreamTakeover(
      session!.token,
      desktopId,
    );
    if (!current()) throw const BrokerException('operation_cancelled');
  }

  Future<RemoteSession> _connectTracks(
    String desktopId,
    TrackPlan plan,
    StreamOptions options, {
    int? displayScale,
  }) async {
    final session = _session, api = _api;
    if (session == null) throw const BrokerException('session_expired', 401);
    if (api is! TrackBrokerApi) {
      throw const BrokerException('track_streaming_unavailable');
    }
    _refuseSamePc(desktopId);
    if (_displayRequests.contains(desktopId) ||
        _desktops.any((m) => m.id == desktopId && m.display.busy)) {
      throw const BrokerException('display_busy');
    }
    final BrokerConnection connection;
    if (_desktops.any((m) => m.id == desktopId && m.requiresProfileTracks)) {
      if (api is! ProfileTrackBrokerApi) {
        throw const BrokerException('track_streaming_unavailable');
      }
      connection = await (api as ProfileTrackBrokerApi).connectProfileTracks(
        session.token,
        desktopId,
        plan,
        options,
        displayScale: displayScale,
      );
    } else {
      connection = await (api as TrackBrokerApi).connectTracks(
        session.token,
        desktopId,
        plan,
        options,
        displayScale: displayScale,
      );
    }
    _checkConnection(connection, session);
    return _remoteSession(connection, session.token, desktopId);
  }

  Future<RemoteSession> _connectScaled(
    String desktopId,
    InitialViewport? viewport,
    StreamOptions options,
    int scale,
  ) async {
    final session = _session, api = _api;
    if (session == null) throw const BrokerException('session_expired', 401);
    if (api is! DisplayScaleBrokerApi) {
      throw const BrokerException('display_not_supported');
    }
    _refuseSamePc(desktopId);
    if (_displayRequests.contains(desktopId) ||
        _desktops.any((m) => m.id == desktopId && m.display.busy)) {
      throw const BrokerException('display_busy');
    }
    final connection = await (api as DisplayScaleBrokerApi).connectScaled(
      session.token,
      desktopId,
      options: options,
      initialViewport: viewport,
      displayScale: scale,
    );
    _checkConnection(connection, session);
    return _remoteSession(connection, session.token, desktopId);
  }

  Future<RemoteSession> _connectViewport(
    String desktopId,
    InitialViewport viewport,
    StreamOptions options,
  ) async {
    final session = _session, api = _api;
    if (session == null) throw const BrokerException('session_expired', 401);
    if (api is! InitialViewportBrokerApi) {
      throw const BrokerException('initial_viewport_unavailable');
    }
    _refuseSamePc(desktopId);
    if (_displayRequests.contains(desktopId) ||
        _desktops.any((m) => m.id == desktopId && m.display.busy)) {
      throw const BrokerException('display_busy');
    }
    final connection = await (api as InitialViewportBrokerApi).connectViewport(
      session.token,
      desktopId,
      viewport,
      options,
    );
    _checkConnection(connection, session);
    return _remoteSession(connection, session.token, desktopId);
  }

  void _applyPower(String desktopId, BrokerPowerResult result, int operation) {
    if (!mounted || _powerRequests[desktopId] != operation) return;
    final power = result.power, task = result.task;
    _powerCanStop[desktopId] = result.canForceStop;
    setState(
      () => _desktops = [
        for (final machine in _desktops)
          if (machine.id != desktopId)
            machine
          else
            machine.withPower(
              state: power.state,
              checkedAt: power.checkedAt,
              stale: power.stale,
              canForceStop: result.canForceStop,
              busy:
                  _powerRequests.containsKey(desktopId) ||
                  task?.isActive == true,
              error: power.error,
              action: task?.action,
              taskStatus: task?.status,
              exitStatus: task?.exitStatus,
              taskAt: task?.checkedAt,
            ),
      ],
    );
  }

  Future<void> _power(
    String desktopId,
    String action, {
    bool force = false,
  }) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (force && api is! ForcedPowerApi) {
      throw const BrokerException('invalid_power_action');
    }
    if (!clientVmPowerActions.contains(action)) {
      throw const BrokerException('invalid_power_action');
    }
    final matches = _desktops.where((machine) => machine.id == desktopId);
    if (matches.isEmpty) throw const BrokerException('desktop_not_found', 404);
    final target = matches.first;
    final pc = target.kind == MachineKind.pc;
    // 정지 may replace this account's own unfinished 종료 when the broker
    // says so (canStop); its request supersedes the shutdown's polling here.
    final replacing = action == 'stop' && target.canStop;
    // A refusal before sending is recorded too: nothing reaches the broker.
    final refused = _displayRequests.contains(desktopId) || target.display.busy
        ? 'display_busy'
        // An approved PC (pc-power-v1): only what the broker offers now.
        : pc
        // By force it answers a refusal this account was just given. The list
        // read after that one may have failed and still say it is under way:
        // the server knows.
        ? force && !_powerRequests.containsKey(desktopId)
              ? null
              : target.pcPowerRefusal(
                  action,
                  pending: _powerRequests.containsKey(desktopId),
                )
        : target.withoutProxmox
        ? 'proxmox_not_configured'
        : target.powerStale || target.powerState == 'unknown'
        ? 'power_status_unavailable'
        : !replacing &&
              (_powerRequests.containsKey(desktopId) || target.powerBusy)
        ? 'power_in_progress'
        : (action == 'start'
              ? target.powerState != 'stopped'
              : target.powerState != 'running')
        ? 'invalid_power_state'
        // A broker before client stop never reports the permission.
        : action == 'stop' && !replacing
        ? 'invalid_power_action'
        : null;
    if (refused != null) {
      if (api is PowerDiagnosticsBrokerApi) {
        (api as PowerDiagnosticsBrokerApi).recordPowerRefused(
          session.token,
          desktopId,
          action,
          refused,
        );
      }
      throw BrokerException(
        refused,
        0,
        refused != 'display_busy'
            ? null
            : _displayRequests.contains(desktopId)
            ? 'monitors'
            : target.display.changing,
      );
    }
    final operation = ++_powerSequence;
    _invalidateListReads();
    _powerRequests[desktopId] = operation;
    _powerCanStop[desktopId] = false;
    // This client's own clock at the request: the tile counts the wait.
    _powerStarted = {..._powerStarted, desktopId: DateTime.now()};
    setState(
      () => _desktops = [
        for (final machine in _desktops)
          if (machine.id != desktopId)
            machine
          else
            machine.withPower(
              state: machine.powerState,
              checkedAt: machine.powerCheckedAt,
              stale: machine.powerStale,
              busy: true,
              error: machine.powerError,
              // Its task is a restart ([clientVmPowerActions]).
              action: action == 'power-cycle' ? 'reboot' : action,
              taskStatus: 'requesting',
            ),
      ],
    );
    final deadline = DateTime.now().add(powerActionLimit(action, pc: pc));
    try {
      var result = await (force
          ? (api as ForcedPowerApi).requestForcedPower(
              session.token,
              desktopId,
              action,
            )
          : api.requestPower(session.token, desktopId, action));
      while (true) {
        if (!mounted || _session != session) {
          throw const BrokerException('session_expired', 401);
        }
        if (_powerRequests[desktopId] != operation) {
          throw const BrokerException('power_superseded');
        }
        _applyPower(desktopId, result, operation);
        final task = result.task;
        if (task == null) throw const BrokerException('invalid_response');
        if (task.status == 'stopped') {
          if (task.exitStatus != 'OK') {
            // A PC's fixed refusal or wake result keeps its own words.
            throw BrokerException(
              pc && pcPowerTaskCodes.contains(task.exitStatus)
                  ? task.exitStatus!
                  : powerTaskFailure(task.exitStatus),
              0,
              pc && task.canForce && api is ForcedPowerApi
                  ? pcPowerForceOffered
                  : null,
            );
          }
          break;
        }
        if (task.status == 'unknown') {
          throw BrokerException(pc ? 'host_no_response' : 'power_task_unknown');
        }
        if (task.status == 'superseded') {
          throw const BrokerException('power_superseded');
        }
        if (DateTime.now().isAfter(deadline)) {
          throw const BrokerException('power_task_timeout');
        }
        await Future<void>.delayed(const Duration(seconds: 1));
        if (_powerRequests[desktopId] != operation) {
          throw const BrokerException('power_superseded');
        }
        if (!mounted || _session != session) {
          throw const BrokerException('session_expired', 401);
        }
        try {
          result = await api.power(session.token, desktopId, taskId: task.id);
        } on BrokerException catch (error) {
          if (error.status >= 500 && DateTime.now().isBefore(deadline)) {
            continue;
          }
          rethrow;
        }
      }
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted &&
          _session == session &&
          _powerRequests[desktopId] == operation) {
        _powerRequests.remove(desktopId);
        _powerCanStop.remove(desktopId);
        _powerStarted = {..._powerStarted}..remove(desktopId);
        await _refresh(quiet: true, force: true);
      }
    }
  }

  Future<DesktopMachine> _prepareConsole(String desktopId) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! ConsoleRecoveryApi) {
      throw const BrokerException('console_recovery_unavailable');
    }
    final matches = _desktops.where((machine) => machine.id == desktopId);
    if (matches.length != 1) {
      throw const BrokerException('desktop_not_found', 404);
    }
    if (_displayRequests.contains(desktopId) ||
        _powerRequests.containsKey(desktopId) ||
        !matches.single.canRecoverConsole) {
      throw const BrokerException('console_busy');
    }
    _invalidateListReads();
    _displayRequests.add(desktopId);
    setState(
      () => _desktops = [
        for (final machine in _desktops)
          if (machine.id == desktopId)
            machine.withDisplay(machine.display.pending())
          else
            machine,
      ],
    );
    try {
      final result = await ConsoleResume(
        api: api as ConsoleRecoveryApi,
        loadDesktops: () => api.desktops(session.token),
        authorized: () => mounted && _session == session && _api == api,
      ).run(session.token, desktopId);
      if (!mounted || _session != session) {
        throw const BrokerException('session_expired', 401);
      }
      _displayRequests.remove(desktopId);
      final updated = _toMachine(result);
      setState(
        () => _desktops = [
          for (final machine in _desktops)
            if (machine.id == desktopId) updated else machine,
        ],
      );
      return updated;
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted && _session == session) {
        _displayRequests.remove(desktopId);
        await _refresh(quiet: true, force: true);
      }
    }
  }

  /// The account's assigned Hosts; every request is still broker-authorized.
  Future<void> Function(BuildContext)? _hostBatchCallback() {
    final session = _session, api = _api, origin = _origin;
    if (_previewOpen ||
        session == null ||
        api == null ||
        api is! HostUpdateBrokerApi ||
        origin == null) {
      return null;
    }
    return (dialogContext) async {
      if (_hostBatch != null) return;
      bool authorized() =>
          mounted &&
          _session == session &&
          identical(_api, api) &&
          _origin == origin &&
          !_previewOpen &&
          _session!.expiresAt.isAfter(widget.clock());
      if (!authorized() || !dialogContext.mounted) {
        throw const BrokerException('session_expired', 401);
      }
      final scope = _HostBatchScope(
        context: dialogContext,
        authorized: authorized,
        machines: _desktops,
      );
      _hostBatch = scope;
      void expired([BrokerException? error]) {
        scope.invalidate();
        if (authorized()) _expired(error);
      }

      final boundApi = _BoundHostUpdateApi(
        api: api as HostUpdateBrokerApi,
        token: session.token,
        scope: scope,
        expired: expired,
      );
      Future<List<DesktopMachine>> observe() async {
        scope.requireCurrent();
        final read = ++_assignedReadSequence;
        try {
          // _refresh intentionally absorbs errors for the launcher. This
          // observer instead returns only a successful authenticated response.
          final fresh = await api.desktops(session.token);
          scope.requireCurrent();
          scope.publish(fresh.map(_toMachine).toList(), read);
          return scope.machines.value;
        } on BrokerException catch (error) {
          if (error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) {
            expired(error);
          }
          rethrow;
        }
      }

      Future<ProductRelease?> latest() async {
        scope.requireCurrent();
        ProductUpdates? catalog;
        try {
          final release = widget.hostUpdateReleaseLoader != null
              ? await widget.hostUpdateReleaseLoader!(origin.toString())
              : await (catalog = ProductUpdates(
                  origin.toString(),
                )).check('host', '0.0.0');
          scope.requireCurrent();
          if (release != null &&
              (release.product != 'host' ||
                  release.url.origin != origin.origin)) {
            throw const UpdateFailure('invalid_catalog');
          }
          return release;
        } finally {
          catalog?.close();
        }
      }

      try {
        await showBulkHostUpdateDialog(
          dialogContext,
          api: boundApi,
          token: session.token,
          server: origin.toString(),
          assignedMachines: scope.machines.value,
          liveMachines: scope.machines,
          refreshAssigned: observe,
          loadRelease: latest,
          administrator: session.isAdministrator,
        );
      } finally {
        if (identical(_hostBatch, scope)) _hostBatch = null;
        scope.dispose();
        if (authorized()) unawaited(_refresh(quiet: true, force: true));
      }
    };
  }

  // The broker repeats assignment and current-release checks.
  Future<void> _hostUpdate(
    String desktopId,
    String version, {
    required bool disconnectSessions,
  }) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! HostUpdateBrokerApi) {
      throw const BrokerException('host_update_unavailable');
    }
    try {
      final state = await (api as HostUpdateBrokerApi).requestHostUpdate(
        session.token,
        desktopId,
        version,
        disconnectSessions: disconnectSessions,
      );
      if (!mounted || _session != session) return;
      setState(
        () => _desktops = [
          for (final machine in _desktops)
            if (machine.id == desktopId)
              machine.withHostUpdate(state)
            else
              machine,
        ],
      );
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted && _session == session) {
        unawaited(_refresh(quiet: true, force: true));
      }
    }
  }

  /// This account's favourite mark (desktop organising). The list shows the
  /// broker's answer; a read that started before it is dropped so it cannot
  /// bring the old mark back.
  Future<void> _setFavorite(String desktopId, bool favorite) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! FavoriteBrokerApi) {
      throw const BrokerException('favorite_unavailable');
    }
    _invalidateListReads();
    try {
      final saved = await (api as FavoriteBrokerApi).setFavorite(
        session.token,
        desktopId,
        favorite,
      );
      if (!mounted || _session != session) return;
      setState(
        () => _desktops = [
          for (final machine in _desktops)
            if (machine.id == desktopId)
              machine.withOrganize(machine.organize.withFavorite(saved))
            else
              machine,
        ],
      );
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    }
  }

  /// A power action the launcher refused before asking (켜기 of a PC nobody
  /// can wake now): one record, as for a refusal decided in [_power].
  void _recordPowerRefused(String desktopId, String action, String code) {
    final session = _session, api = _api;
    if (session == null || api is! PowerDiagnosticsBrokerApi) return;
    (api as PowerDiagnosticsBrokerApi).recordPowerRefused(
      session.token,
      desktopId,
      action,
      code,
    );
  }

  /// 연결 that this screen did not take (recordConnectStep stage 27): nothing
  /// reaches the server then, so the press leaves a record here.
  void _recordConnectRefused(String desktopId, int reason) {
    final session = _session, api = _api;
    if (session == null || api is! HttpBrokerApi) return;
    api.recordConnectStep(
      session.token,
      desktopId,
      27,
      ok: false,
      reason: reason,
    );
  }

  /// 절전하지 않기 of an approved PC (host-awake-v1). The list shows the
  /// broker's answer; a read that started before it is dropped so it cannot
  /// bring the old state back.
  Future<bool> _setPcAwake(String desktopId, bool enabled) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! PcAwakeBrokerApi) {
      throw const BrokerException('pc_awake_unavailable');
    }
    _invalidateListReads();
    try {
      final held = await (api as PcAwakeBrokerApi).setPcAwake(
        session.token,
        desktopId,
        enabled,
      );
      if (!mounted || _session != session) return held;
      // A list read begun while the request ran still carries the old choice.
      _invalidateListReads();
      setState(
        () => _desktops = [
          for (final machine in _desktops)
            if (machine.id == desktopId)
              machine.withPcPower(machine.pcPower.withAwake(held))
            else
              machine,
        ],
      );
      return held;
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    }
  }

  /// Saves this account's whole group list (desktop groups). The list shows
  /// the broker's answer at once (a deleted group's desktops in none), and a
  /// read of the list follows; a read that started before is dropped.
  Future<List<DesktopGroup>> _saveGroups(List<DesktopGroupDraft> groups) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! DesktopGroupBrokerApi) {
      throw const BrokerException('groups_unavailable');
    }
    _invalidateListReads();
    try {
      final saved = await (api as DesktopGroupBrokerApi).saveDesktopGroups(
        session.token,
        groups,
      );
      if (mounted && _session == session) {
        final ids = {for (final group in saved) group.id};
        setState(() {
          _groups = saved;
          _groupsOf = session;
          _desktops = [
            for (final machine in _desktops)
              if (machine.organize.group != null &&
                  !ids.contains(machine.organize.group))
                machine.withOrganize(machine.organize.withGroup(null))
              else
                machine,
          ];
        });
      }
      return saved;
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted && _session == session) {
        unawaited(_refresh(quiet: true, force: true));
      }
    }
  }

  /// Puts one desktop in a group of this account, or in none.
  Future<void> _setGroup(String desktopId, String? group) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (api is! DesktopGroupBrokerApi) {
      throw const BrokerException('groups_unavailable');
    }
    _invalidateListReads();
    try {
      final saved = await (api as DesktopGroupBrokerApi).setDesktopGroup(
        session.token,
        desktopId,
        group,
      );
      if (!mounted || _session != session) return;
      setState(
        () => _desktops = [
          for (final machine in _desktops)
            if (machine.id == desktopId)
              machine.withOrganize(machine.organize.withGroup(saved))
            else
              machine,
        ],
      );
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted && _session == session) {
        unawaited(_refresh(quiet: true, force: true));
      }
    }
  }

  Future<DesktopMachine> _configureDisplays(String desktopId, int count) async {
    final session = _session, api = _api;
    if (session == null || api == null) {
      throw const BrokerException('session_expired', 401);
    }
    if (count != 1 && count != 2) {
      throw const BrokerException('invalid_display_count');
    }
    final matches = _desktops.where((m) => m.id == desktopId);
    if (matches.isEmpty) throw const BrokerException('desktop_not_found', 404);
    final target = matches.first;
    if (_displayRequests.contains(desktopId) || target.display.busy) {
      throw const BrokerException('display_busy');
    }
    if (_powerRequests.containsKey(desktopId) || target.powerBusy) {
      throw const BrokerException('power_in_progress');
    }
    if (!target.canConfigureDisplays) {
      throw const BrokerException('display_not_supported');
    }
    _invalidateListReads();
    _displayRequests.add(desktopId);
    setState(
      () => _desktops = [
        for (final m in _desktops)
          if (m.id == desktopId) m.withDisplay(m.display.pending()) else m,
      ],
    );
    final deadline = DateTime.now().add(const Duration(seconds: 30));
    try {
      var state = await api
          .configureDisplays(session.token, desktopId, count)
          .timeout(
            const Duration(seconds: 30),
            onTimeout: () =>
                throw const BrokerException('display_operation_timeout'),
          );
      final id = state.operation?.id;
      if (id == null || state.operation?.requestedCount != count) {
        throw const BrokerException('invalid_response');
      }
      while (true) {
        if (!mounted || _session != session) {
          throw const BrokerException('session_expired', 401);
        }
        setState(
          () => _desktops = [
            for (final m in _desktops)
              if (m.id == desktopId) m.withDisplay(state) else m,
          ],
        );
        final op = state.operation;
        if (op?.id != id || op?.requestedCount != count) {
          throw const BrokerException('invalid_response');
        }
        if (op?.status == 'failed') {
          throw BrokerException('display_operation_failed', 0, op?.error);
        }
        if (op?.status == 'unknown') {
          throw const BrokerException('display_operation_unknown');
        }
        if (state.applied(count, id)) {
          // Obtain the newly advertised monitor IDs instead of deriving topology from a command ACK.
          final fresh = await api
              .desktops(session.token)
              .timeout(
                deadline.difference(DateTime.now()).isNegative
                    ? Duration.zero
                    : deadline.difference(DateTime.now()),
                onTimeout: () =>
                    throw const BrokerException('display_operation_timeout'),
              );
          if (!mounted || _session != session) {
            throw const BrokerException('session_expired', 401);
          }
          final match = fresh.where((m) => m.id == desktopId);
          if (match.isEmpty) {
            throw const BrokerException('desktop_not_found', 404);
          }
          final desktop = match.first;
          final ids = desktop.monitors.map((m) => m.id).toSet();
          if (desktop.virtualMonitorControl &&
              desktop.hostConnected == true &&
              desktop.display.applied(count, id) &&
              desktop.monitors.length == count &&
              ids.length == count &&
              ids.contains('0') &&
              (count == 1 || ids.contains('1'))) {
            _displayRequests.remove(desktopId);
            setState(() => _desktops = fresh.map(_toMachine).toList());
            return _desktops.firstWhere((m) => m.id == desktopId);
          }
        }
        if (DateTime.now().isAfter(deadline)) {
          throw const BrokerException('display_operation_timeout');
        }
        await Future<void>.delayed(const Duration(seconds: 1));
        if (!mounted || _session != session) {
          throw const BrokerException('session_expired', 401);
        }
        try {
          state = await api
              .display(session.token, desktopId, operationId: id)
              .timeout(
                deadline.difference(DateTime.now()).isNegative
                    ? Duration.zero
                    : deadline.difference(DateTime.now()),
                onTimeout: () =>
                    throw const BrokerException('display_operation_timeout'),
              );
        } on BrokerException catch (error) {
          if (error.status >= 500 && DateTime.now().isBefore(deadline)) {
            continue;
          }
          rethrow;
        }
      }
    } on BrokerException catch (error) {
      if ((error.status == 401 ||
              pcLoginTerminalCode(error.code, error.status) != null) &&
          mounted &&
          _session == session) {
        _expired(error);
      }
      rethrow;
    } finally {
      if (mounted && _session == session) {
        _displayRequests.remove(desktopId);
        unawaited(_refresh(quiet: true, force: true));
      }
    }
  }

  @override
  Widget build(BuildContext context) {
    final batch = _hostBatch;
    if (batch != null && !batch.current) batch.invalidate();
    return _buildApp();
  }

  Widget _buildApp() => ThemedApp(
    appearance: _appearance,
    confirmExit: widget.confirmExit,
    tray: _tray,
    trayMemory: _launcherMemory,
    sessionAccess: _sessionAccess,
    mfaHost: _mfa,
    beforeExit: _endSignInBeforeExit,
    home: _previewOpen || _session != null
        ? WorkspaceShell(
            sessionAccess: _previewOpen ? null : _sessionAccess,
            onSignOut: _logout,
            signOutError: _previewOpen ? null : _signOutError,
            onRefresh: _refresh,
            onRecheck: () => unawaited(_refresh(check: true)),
            onStartWaits: _previewOpen ? null : _followStarts,
            onChangePassword: _previewOpen ? null : _changePassword,
            onManageMfa: !_previewOpen && _canManageMfa ? _manageMfa : null,
            onConnect: _previewOpen ? null : _connect,
            onReadDesktop: _previewOpen ? null : _readStreamDesktop,
            onCheckTakeover:
                _previewOpen || _api is! StreamTakeoverPreflightBrokerApi
                ? null
                : _checkStreamTakeover,
            onConfirmTakeover:
                _previewOpen || _api is! ConfirmedTakeoverBrokerApi
                ? null
                : _confirmStreamTakeover,
            onOpenWindow: _previewOpen || !_detachedWindows
                ? null
                : _openWindow,
            onPrepareWindow: _previewOpen || !_detachedWindows
                ? null
                : _prepareWindow,
            onShowWindow: _previewOpen || !_detachedWindows
                ? null
                : _showWindow,
            onOpenConsole: _previewOpen ? null : _openNegotiatedConsole,
            onEndConsoles: _previewOpen || _api is! ConsoleTakeoverBrokerApi
                ? null
                : _endConsoles,
            onConnectTracks: _previewOpen ? null : _connectTracks,
            onConnectViewport: _previewOpen ? null : _connectViewport,
            onConnectScaled: _previewOpen || _api is! DisplayScaleBrokerApi
                ? null
                : _connectScaled,
            onConnectTracksScaled: _previewOpen || _api is! TrackBrokerApi
                ? null
                : (desktopId, plan, options, scale) => _connectTracks(
                    desktopId,
                    plan,
                    options,
                    displayScale: scale,
                  ),
            onPrepareConsole: _previewOpen || _api is! ConsoleRecoveryApi
                ? null
                : _prepareConsole,
            onPower: _previewOpen ? null : _power,
            pcPowerNow: _pcPowerNow,
            onForcedPower: _previewOpen
                ? null
                : (desktopId, action) =>
                      _power(desktopId, action, force: true),
            onConfigureDisplays: _previewOpen ? null : _configureDisplays,
            administrator: !_previewOpen && _session?.isAdministrator == true,
            onHostUpdate: _previewOpen || _api is! HostUpdateBrokerApi
                ? null
                : _hostUpdate,
            onHostBatchUpdate: _hostBatchCallback(),
            onFavorite: _previewOpen || _api is! FavoriteBrokerApi
                ? null
                : _setFavorite,
            onAwake: _previewOpen || _api is! PcAwakeBrokerApi
                ? null
                : _setPcAwake,
            onPowerRefused: _previewOpen ? null : _recordPowerRefused,
            onConnectRefused: _previewOpen ? null : _recordConnectRefused,
            // Desktop groups only where the broker keeps them.
            groups: _previewOpen || _api is! DesktopGroupBrokerApi
                ? null
                : _shownGroups,
            onSaveGroups: _previewOpen || _api is! DesktopGroupBrokerApi
                ? null
                : _saveGroups,
            onSetGroup: _previewOpen || _api is! DesktopGroupBrokerApi
                ? null
                : _setGroup,
            localMonitors: _localMonitors,
            machines: _previewOpen ? previewDesktops : _desktops,
            isDemo: _previewOpen,
            displayName: _session?.username ?? l10n.demo,
            busy: _busy,
            signingOut: !_previewOpen && _signingOut,
            powerStarted: _previewOpen ? const {} : _powerStarted,
            error: _error,
            notice: _restartShown && !_previewOpen
                ? serverRestartingMessage
                : null,
            otherDevice: _previewOpen || _api is! OtherDevicesBrokerApi
                ? null
                : _otherDevice,
            onSignOutOther: _signOutOther,
            serverOrigin: _origin?.toString() ?? l10n.notSet,
            launcherMemory: _launcherMemory,
            sessionGuideEnabled: !_previewOpen && _session != null,
            guideAccountKey: _origin == null
                ? null
                : sessionGuideAccountKey(_origin!, _session?.accountId),
            thumbnails: _previewOpen ? null : _thumbnailSource,
            previews: _previewOpen ? null : _previewSource,
            catalogChanges: _previewOpen ? null : _catalogPushes.stream,
            desktopChoice: _previewOpen ? null : _trayChoice,
            notices: _previewOpen ? null : _notices,
            noticesActive: _foreground,
            onMonitoring: _previewOpen ? null : _monitoringCallback(),
            liveChannel: _previewOpen ? null : _liveChannel,
            listGeneration: _listGeneration,
            checkClientUpdate:
                _previewOpen || _origin == null || widget.updateCheck == null
                ? null
                : () => widget.updateCheck!(_origin.toString()),
            offerClientUpdate: !_previewOpen,
          )
        : Builder(
            builder: (loginContext) => SignInScreen(
              onLogin: (name, password) => _login(loginContext, name, password),
              onInitialPassword: _setInitialPassword,
              onRestored: _updated ? _signInAfterUpdate : null,
              onInputMethodState: _observedInputMethod,
              serverOrigin: _origin,
              onServerChanged: _changeServer,
              loginMemory: widget.loginMemory,
              busy: _busy,
              error: _error,
              // The line was about the attempt before this edit.
              onEdited: () {
                if (_error != null && !_busy) setState(() => _error = null);
              },
              onPreview: widget.enableDemo
                  ? () => setState(() {
                      _previewOpen = true;
                      _error = null;
                    })
                  : null,
            ),
          ),
  );
}

/// An update panel is bound to the account/API/origin that opened it. Closing
/// a revoked panel never cancels a POST or an operation already accepted.
class _HostBatchScope {
  _HostBatchScope({
    required BuildContext context,
    required this.authorized,
    required List<DesktopMachine> machines,
  }) : machines = ValueNotifier(List.unmodifiable(machines)),
       navigator = Navigator.of(context),
       anchor = ModalRoute.of(context);
  final bool Function() authorized;
  final ValueNotifier<List<DesktopMachine>> machines;
  final NavigatorState navigator;
  final ModalRoute<dynamic>? anchor;
  bool invalidated = false, disposed = false;
  int _lastRead = 0;
  bool get current => !invalidated && !disposed && authorized();
  void requireCurrent() {
    // Closing a panel retires its callbacks, not the working broker login.
    if (disposed) throw const BrokerException('host_update_panel_closed', 409);
    if (current) return;
    invalidate();
    throw const BrokerException('session_expired', 401);
  }

  void publish(List<DesktopMachine> fresh, int read) {
    if (!current || read < _lastRead) return;
    _lastRead = read;
    machines.value = List.unmodifiable(fresh);
  }

  void invalidate() {
    if (invalidated || disposed) return;
    invalidated = true;
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (disposed) return;
      machines.value = const [];
      if (navigator.mounted && anchor?.isActive == true) {
        navigator.popUntil(
          (route) => identical(route, anchor) || route.isFirst,
        );
      }
    });
  }

  void dispose() {
    if (disposed) return;
    disposed = true;
    machines.dispose();
  }
}

class _BoundHostUpdateApi
    implements HostUpdateBrokerApi, HostUpdateBatchBrokerApi {
  _BoundHostUpdateApi({
    required this.api,
    required this.token,
    required this.scope,
    required this.expired,
  });
  final HostUpdateBrokerApi api;
  final String token;
  final _HostBatchScope scope;
  final void Function([BrokerException? error]) expired;
  @override
  Future<HostUpdateState> requestHostUpdate(
    String requestToken,
    String desktopId,
    String version, {
    bool disconnectSessions = false,
  }) async {
    scope.requireCurrent();
    if (requestToken != token) {
      throw const BrokerException('permission_denied', 403);
    }
    final assigned = scope.machines.value.where(
      (machine) => machine.id == desktopId,
    );
    if (assigned.isEmpty) throw const BrokerException('desktop_not_found', 404);
    if (assigned.first.hostUpdate.latestVersion != version) {
      throw const BrokerException('host_release_unavailable', 409);
    }
    try {
      // The broker ends only what this account may end (its own
      // connections, or all of them for an administrator).
      final result = await api.requestHostUpdate(
        token,
        desktopId,
        version,
        disconnectSessions: disconnectSessions,
      );
      scope.requireCurrent();
      return result;
    } on BrokerException catch (error) {
      if (error.status == 401 ||
          pcLoginTerminalCode(error.code, error.status) != null) {
        expired(error);
      }
      rethrow;
    }
  }

  @override
  bool get hostUpdateBatch {
    final Object inner = api;
    return inner is HostUpdateBatchBrokerApi && inner.hostUpdateBatch;
  }

  /// As for one desktop: only desktops of this sign-in's list, at the
  /// release the list names; the broker authorizes each one again.
  @override
  Future<Map<String, HostUpdateBatchResult>> requestHostUpdates(
    String requestToken,
    List<String> desktopIds,
    String version, {
    bool disconnectSessions = false,
  }) async {
    scope.requireCurrent();
    if (requestToken != token) {
      throw const BrokerException('permission_denied', 403);
    }
    final Object inner = api;
    if (inner is! HostUpdateBatchBrokerApi || !inner.hostUpdateBatch) {
      throw const BrokerException('not_found', 404);
    }
    final listed = {
      for (final machine in scope.machines.value) machine.id: machine,
    };
    final answers = <String, HostUpdateBatchResult>{};
    final ask = <String>[];
    for (final id in desktopIds) {
      final machine = listed[id];
      if (machine == null) {
        answers[id] = const HostUpdateBatchResult.refused('desktop_not_found');
      } else if (machine.hostUpdate.latestVersion != version) {
        answers[id] = const HostUpdateBatchResult.refused(
          'host_release_unavailable',
        );
      } else {
        ask.add(id);
      }
    }
    if (ask.isEmpty) return answers;
    try {
      final result = await inner.requestHostUpdates(
        token,
        ask,
        version,
        disconnectSessions: disconnectSessions,
      );
      scope.requireCurrent();
      // The broker found this sign-in ended while it went through the list.
      if (result.values.any((answer) => answer.code == 'session_expired')) {
        expired(const BrokerException('session_expired', 401));
      }
      return {...answers, ...result};
    } on BrokerException catch (error) {
      if (error.status == 401 ||
          pcLoginTerminalCode(error.code, error.status) != null) {
        expired(error);
      }
      rethrow;
    }
  }
}

enum _Silent { signedIn, noPassword, rejected, unreachable }
