import 'dart:convert';
import 'dart:io';

import '../models/session_display_mode.dart';
import 'input_method_state.dart';
import 'user_data_path.dart';
import 'session_bar_memory.dart';
import 'session_guide_memory.dart';

/// Local presentation only; never part of broker authentication or VM policy.
enum LauncherView {
  cards,
  list,
  mini,
  explorer,
  monitorWall,
  dock;

  bool get usesPreviews => this != list && this != mini;

  bool get isScene => this == explorer || this == monitorWall || this == dock;

  static LauncherView fromName(Object? value) =>
      values.where((view) => view.name == value).firstOrNull ?? cards;
}

/// The 분류 chip, the 상태 and 구분 filters and the sort one account last
/// chose (never the search text), and the group sections it folded.
class OrganizePreference {
  const OrganizePreference({
    this.chip = 'all',
    this.status = 'all',
    this.sort = 'number',
    this.kind = 'all',
    this.folded = const [],
  });
  final String chip, status, sort, kind;

  /// The folded sections' keys (DesktopSection.key), on this device only.
  final List<String> folded;

  static const _statuses = {'all', 'running', 'stopped'};
  static const _kinds = {'all', 'vm', 'pc'};

  /// The folded keys a saved file may hold: strings of a sane size, at most
  /// one per possible section.
  static List<String> foldedFrom(Object? raw) {
    if (raw is! List) return const [];
    final keys = <String>[];
    for (final key in raw) {
      if (key is String &&
          key.isNotEmpty &&
          key.length <= 140 &&
          !keys.contains(key)) {
        keys.add(key);
      }
      if (keys.length >= 64) break;
    }
    return List.unmodifiable(keys);
  }

  /// Older versions kept 실행 중 / 꺼짐 as chips: they read as the 상태 filter
  /// now, and an unknown status or kind means 전체.
  OrganizePreference migrated() {
    var chip = this.chip, status = this.status;
    if ((chip == 'running' || chip == 'stopped') && status == 'all') {
      status = chip;
    }
    if (chip == 'running' || chip == 'stopped') chip = 'all';
    if (!_statuses.contains(status)) status = 'all';
    return OrganizePreference(
      chip: chip,
      status: status,
      sort: sort,
      kind: _kinds.contains(kind) ? kind : 'all',
      folded: folded,
    );
  }
}

/// Per-user launcher conveniences: the last desktop opened on each server, the
/// desktops whose window was left in full screen (session-mode-v1) and local
/// view choices. Never keeps credentials, tokens or screen content.
class LauncherPreferences {
  const LauncherPreferences({
    this.lastDesktop,
    this.modes = const {},
    this.carried = const {},
    this.organize = const {},
    LauncherView view = LauncherView.cards,
    this.showPreviews = true,
    this.smallCards = false,
  }) : _legacyView = view;
  final String? lastDesktop;

  /// session-mode-v1: how each desktop's window was left, by desktop id. A
  /// desktop opens that way again, so its stream starts at the size its user
  /// works at: in the field half of all connections were put in full screen
  /// within seconds, and each of those started the stream a second time
  /// (about a second without a moving picture). Only full screen counts
  /// ([modeFor]); anything else opens in a window.
  final Map<String, SessionDisplayMode> modes;

  /// More desktops than one person opens; beyond it the oldest is forgotten.
  static const mostModes = 256;

  /// The desktops that took full screen over from the id they had before
  /// ([takingOver]). Each does so once: put in a window after that it stays
  /// one, which [modes] alone could not tell from a desktop never opened.
  final Set<String> carried;
  // Keep old serialized names/API inputs readable, while every launcher uses
  // the one responsive card layout selected by the user.
  final LauncherView _legacyView;
  LauncherView get view =>
      _legacyView == LauncherView.cards ? _legacyView : LauncherView.cards;
  final bool showPreviews;

  /// 작게: the same cards drawn smaller, more to a row (보통 when false).
  final bool smallCards;

  LauncherPreferences withView(
    LauncherView view, {
    bool? showPreviews,
    bool? smallCards,
  }) => LauncherPreferences(
    lastDesktop: lastDesktop,
    modes: modes,
    carried: carried,
    organize: organize,
    view: view,
    showPreviews: showPreviews ?? this.showPreviews,
    smallCards: smallCards ?? this.smallCards,
  );

  /// By account name on this server.
  final Map<String, OrganizePreference> organize;

  OrganizePreference organizeFor(String account) =>
      organize[account] ?? const OrganizePreference();

  LauncherPreferences withOrganize(String account, OrganizePreference value) =>
      LauncherPreferences(
        lastDesktop: lastDesktop,
        modes: modes,
        carried: carried,
        organize: {...organize, account: value},
        view: view,
        showPreviews: showPreviews,
        smallCards: smallCards,
      );

  /// What the ordinary connection opens [desktopId] in: full screen or a
  /// window, whichever of the two its window was in last. "모든 모니터" is
  /// never the answer and changes nothing here: it needs two monitors and a
  /// Host that streams two outputs, which the launcher checks when it is
  /// chosen, so it stays a choice of its own each time.
  SessionDisplayMode modeFor(String desktopId) =>
      modes[desktopId] == SessionDisplayMode.fullscreen
      ? SessionDisplayMode.fullscreen
      : SessionDisplayMode.windowed;

  /// The user opened [desktopId] in [mode].
  LauncherPreferences opened(String desktopId, SessionDisplayMode mode) =>
      _with(lastDesktop: desktopId, modes: _left(desktopId, mode));

  /// The user put the open window of [desktopId] in [mode]. The same object
  /// when that changes nothing to remember.
  LauncherPreferences left(String desktopId, SessionDisplayMode mode) =>
      mode == SessionDisplayMode.allMonitors || modeFor(desktopId) == mode
      ? this
      : _with(lastDesktop: lastDesktop, modes: _left(desktopId, mode));

  /// A desktop that became a VM or a local PC has a new id ([formerIds]: the
  /// one before it by the id of today) and opens as it was left under the old
  /// one. Copied, never moved: a server restored from a backup lists the old
  /// id again. The same object when there is nothing to take over.
  LauncherPreferences takingOver(Map<String, String> formerIds) {
    final ids = [
      for (final MapEntry(key: id, value: former) in formerIds.entries)
        if (!carried.contains(id) &&
            modeFor(former) == SessionDisplayMode.fullscreen)
          id,
    ];
    if (ids.isEmpty) return this;
    final next = {
      ...modes,
      for (final id in ids) id: SessionDisplayMode.fullscreen,
    };
    while (next.length > mostModes) {
      next.remove(next.keys.first);
    }
    final known = {...carried, ...ids};
    return _with(
      lastDesktop: lastDesktop,
      modes: Map.unmodifiable(next),
      carried: Set.unmodifiable(
        known.skip(known.length > mostModes ? known.length - mostModes : 0),
      ),
    );
  }

  Map<String, SessionDisplayMode> _left(
    String desktopId,
    SessionDisplayMode mode,
  ) {
    final next = {
      for (final entry in modes.entries)
        if (entry.value == SessionDisplayMode.fullscreen &&
            (entry.key != desktopId || mode == SessionDisplayMode.allMonitors))
          entry.key: entry.value,
    };
    if (mode == SessionDisplayMode.fullscreen) {
      next[desktopId] = SessionDisplayMode.fullscreen;
    }
    while (next.length > mostModes) {
      next.remove(next.keys.first);
    }
    return Map.unmodifiable(next);
  }

  LauncherPreferences _with({
    required String? lastDesktop,
    required Map<String, SessionDisplayMode> modes,
    Set<String>? carried,
  }) => LauncherPreferences(
    lastDesktop: lastDesktop,
    modes: modes,
    carried: carried ?? this.carried,
    organize: organize,
    view: view,
    showPreviews: showPreviews,
    smallCards: smallCards,
  );
}

abstract class LauncherMemory {
  Future<LauncherPreferences> load(String server);
  Future<void> save(String server, LauncherPreferences preferences);

  /// Drops what an earlier client saved for "마우스 가두기" (마우스 잠금 is
  /// the one lock); it is never read.
  Future<void> forgetPointerConfinement();

  // "마우스 잠금" (formerly 게임 마우스) is not remembered: every connection
  // starts with it off. A `gameMouse` key an earlier
  // client left in session.json is ignored, and dropped with the above.

  /// Whether the one-time "keeps running in the tray" notice was shown.
  /// Kept once for this PC user across servers; never sent to a broker.
  Future<bool> loadTrayNoticeShown();
  Future<void> saveTrayNoticeShown();
}

/// Keeps preferences for this process only (tests and previews).
class SessionLauncherMemory
    implements
        LauncherMemory,
        SessionGuideStoreProvider,
        SessionBarMemoryProvider,
        InputMethodObservationStore {
  SessionLauncherMemory();
  @override
  final SessionGuideStore sessionGuideStore = MemorySessionGuideStore();
  final _bars = <String, SessionBarMemory>{};
  @override
  SessionBarMemory? sessionBar(String? accountKey) => accountKey == null
      ? null
      : _bars[accountKey] ??= ProcessSessionBarMemory();
  final _values = <String, LauncherPreferences>{};
  bool _trayNoticeShown = false;
  var _inputMethods = const <InputMethodObservation>[];
  @override
  Future<List<InputMethodObservation>> loadInputMethodObservations() async =>
      List.of(_inputMethods);
  @override
  Future<void> saveInputMethodObservations(
    List<InputMethodObservation> seen,
  ) async {
    _inputMethods = List.of(seen);
  }

  @override
  Future<LauncherPreferences> load(String server) async =>
      _values[server] ?? const LauncherPreferences();
  @override
  Future<void> save(String server, LauncherPreferences preferences) async {
    _values[server] = preferences;
  }

  @override
  Future<void> forgetPointerConfinement() async {}

  @override
  Future<bool> loadTrayNoticeShown() async => _trayNoticeShown;
  @override
  Future<void> saveTrayNoticeShown() async {
    _trayNoticeShown = true;
  }
}

/// `%LOCALAPPDATA%\Multitap\Client\launcher.json`, keyed by server origin.
/// Earlier clients kept session-window choices beside it in [sessionFile]
/// (`session.json`); none is kept there any more.
class FileLauncherMemory
    implements
        LauncherMemory,
        SessionGuideStoreProvider,
        SessionBarMemoryProvider,
        InputMethodObservationStore {
  FileLauncherMemory(this.file, {File? sessionFile})
    : sessionFile = sessionFile ?? File('${file.parent.path}/session.json');
  final File file, sessionFile;
  @override
  late final SessionGuideStore sessionGuideStore = FileSessionGuideStore(
    Directory('${file.parent.path}/session-guides'),
  );
  @override
  SessionBarMemory? sessionBar(String? accountKey) =>
      isSessionGuideAccountKey(accountKey)
      ? FileSessionBarMemory(
          File('${file.parent.path}/session-bars/$accountKey.json'),
        )
      : null;

  factory FileLauncherMemory.windows() {
    final root = Platform.environment['LOCALAPPDATA'];
    if (root == null || root.isEmpty) {
      throw StateError('Windows app data directory is unavailable.');
    }
    return FileLauncherMemory(File('$root/Multitap/Client/launcher.json'));
  }

  Future<Map<String, Object?>> _readSession() async {
    try {
      final value = jsonDecode(await sessionFile.readAsString());
      return value is Map ? value.cast<String, Object?>() : {};
    } on FileSystemException {
      return {};
    } on FormatException {
      return {};
    }
  }

  /// The keys earlier clients saved: 마우스 가두기 and 게임 마우스.
  static const _retiredSessionKeys = ['confinePointer', 'gameMouse'];

  /// Removes them; the file goes too once nothing else is in it.
  @override
  Future<void> forgetPointerConfinement() async {
    final session = await _readSession();
    if (!_retiredSessionKeys.any(session.containsKey)) return;
    _retiredSessionKeys.forEach(session.remove);
    if (session.isEmpty) {
      await sessionFile.delete();
    } else {
      await writeUserDataFile(sessionFile, jsonEncode(session));
    }
  }

  /// Client-wide flags live beside the per-server entries in the dashboard's
  /// launcher file, under a key no server origin can equal.
  static const _clientKey = '_client';

  @override
  Future<bool> loadTrayNoticeShown() async {
    final entry = (await _read())[_clientKey];
    return entry is Map && entry['trayNoticeShown'] == true;
  }

  @override
  Future<void> saveTrayNoticeShown() async {
    final all = await _read();
    final entry = all[_clientKey];
    all[_clientKey] = {if (entry is Map) ...entry, 'trayNoticeShown': true};
    await writeUserDataFile(file, jsonEncode(all));
  }

  /// The IME observations waiting for a sign-in, beside the client-wide flags.
  static const _inputMethodKey = 'inputMethod';

  @override
  Future<List<InputMethodObservation>> loadInputMethodObservations() async {
    final entry = (await _read())[_clientKey];
    return InputMethodObservation.listFrom(
      entry is Map ? entry[_inputMethodKey] : null,
    );
  }

  @override
  Future<void> saveInputMethodObservations(
    List<InputMethodObservation> seen,
  ) async {
    final all = await _read();
    final entry = all[_clientKey];
    final kept = entry is Map && entry.containsKey(_inputMethodKey);
    // Nothing kept and nothing to keep: the file is not written.
    if (seen.isEmpty && !kept) return;
    final next = <Object?, Object?>{if (entry is Map) ...entry}
      ..remove(_inputMethodKey);
    if (seen.isNotEmpty) {
      next[_inputMethodKey] = [for (final item in seen) item.toJson()];
    }
    if (next.isEmpty) {
      all.remove(_clientKey);
    } else {
      all[_clientKey] = next;
    }
    await writeUserDataFile(file, jsonEncode(all));
  }

  static final _id = RegExp(r'^[A-Za-z0-9._:-]{1,128}$');

  Future<Map<String, dynamic>> _read() async {
    try {
      final value = jsonDecode(await file.readAsString());
      return value is Map<String, dynamic> ? value : {};
    } on FileSystemException {
      return {};
    } on FormatException {
      return {};
    }
  }

  @override
  Future<LauncherPreferences> load(String server) async {
    final entry = (await _read())[server];
    if (entry is! Map) return const LauncherPreferences();
    final last = entry['lastDesktop'];
    final organize = <String, OrganizePreference>{};
    final rawOrganize = entry['organize'];
    if (rawOrganize is Map) {
      for (final item in rawOrganize.entries) {
        final value = item.value;
        if (item.key is! String ||
            (item.key as String).isEmpty ||
            (item.key as String).length > 128 ||
            value is! Map) {
          continue;
        }
        final chip = value['chip'], status = value['status'];
        final sort = value['sort'], kind = value['kind'];
        organize[item.key as String] = OrganizePreference(
          chip: chip is String && chip.isNotEmpty && chip.length <= 140
              ? chip
              : 'all',
          status: status is String && status.length <= 16 ? status : 'all',
          sort: sort is String && sort.length <= 16 ? sort : 'number',
          kind: kind is String && kind.length <= 16 ? kind : 'all',
          folded: OrganizePreference.foldedFrom(value['folded']),
        ).migrated();
      }
    }
    // session-mode-v1: the ids of the desktops left in full screen. The
    // `modes` key of clients before 2026-11 is not read: what it held was the
    // mode a desktop was opened in, long ago.
    final modes = <String, SessionDisplayMode>{};
    final rawFullscreen = entry['fullscreen'];
    if (rawFullscreen is List) {
      for (final id in rawFullscreen) {
        if (id is String && _id.hasMatch(id)) {
          modes[id] = SessionDisplayMode.fullscreen;
        }
        if (modes.length >= LauncherPreferences.mostModes) break;
      }
    }
    final carried = <String>{};
    if (entry['carried'] case final List<Object?> ids) {
      for (final id in ids.take(LauncherPreferences.mostModes)) {
        if (id is String && _id.hasMatch(id)) carried.add(id);
      }
    }
    return LauncherPreferences(
      lastDesktop: last is String && _id.hasMatch(last) ? last : null,
      modes: modes,
      carried: carried,
      organize: organize,
      view: LauncherView.fromName(entry['view']),
      showPreviews: entry['showPreviews'] != false,
      smallCards: entry['cards'] == 'small',
    );
  }

  @override
  Future<void> save(String server, LauncherPreferences preferences) async {
    final all = await _read();
    all[server] = {
      'view': preferences.view.name,
      'showPreviews': preferences.showPreviews,
      if (preferences.smallCards) 'cards': 'small',
      if (preferences.lastDesktop != null)
        'lastDesktop': preferences.lastDesktop,
      if (preferences.modes.values.contains(SessionDisplayMode.fullscreen))
        'fullscreen': [
          for (final entry in preferences.modes.entries)
            if (entry.value == SessionDisplayMode.fullscreen &&
                _id.hasMatch(entry.key))
              entry.key,
        ],
      if (preferences.carried.isNotEmpty) 'carried': [...preferences.carried],
      if (preferences.organize.isNotEmpty)
        'organize': {
          for (final entry in preferences.organize.entries)
            entry.key: {
              'chip': entry.value.chip,
              'status': entry.value.status,
              'sort': entry.value.sort,
              'kind': entry.value.kind,
              if (entry.value.folded.isNotEmpty) 'folded': entry.value.folded,
            },
        },
    };
    await writeUserDataFile(file, jsonEncode(all));
  }
}
