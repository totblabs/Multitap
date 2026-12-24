import 'dart:convert';
import 'dart:io';
import 'dart:math';

import 'show_rate.dart';
import 'user_data_path.dart';

/// What this PC's streams taught about the rates it shows (show-rate-v1,
/// show_rate.dart), by graphics adapter and decode path, kept in
/// `%LOCALAPPDATA%\Multitap\showing.json`.
///
/// The launcher and every session window are processes of their own with
/// their own copy: each reads the file when it starts and before it decides,
/// and adds what it measured to the file's records (as DecodeSettings does
/// with the decode paths).
class ShowRateSettings {
  const ShowRateSettings(this.file);
  final File file;

  factory ShowRateSettings.windows() {
    final root = Platform.environment['LOCALAPPDATA'];
    if (root == null || root.isEmpty) {
      throw StateError('Windows app data directory is unavailable.');
    }
    return ShowRateSettings(File('$root/Multitap/showing.json'));
  }

  static ShowRateSettings? _store;

  /// The graphics adapter Flutter renders on ("vendor:device"); null when it
  /// is not known (then nothing is learned and no rate is held).
  static String? adapter;

  /// Seconds since 1970; tests replace it.
  static int Function() now = _now;
  static int _now() => DateTime.now().millisecondsSinceEpoch ~/ 1000;

  /// Records as last read from the file, what this process measured since,
  /// and the part of that which is being written to the file right now. Keys:
  /// "adapter/path".
  static Map<String, ShowRateMemory> _stored = {};
  static final Map<String, ShowRateMemory> _measured = {};
  static Map<String, ShowRateMemory> _writing = const {};
  static double _unsaved = 0;
  static Future<void>? _saving;
  static Future<void> _fileWork = Future.value();

  static Future<T> _inTurn<T>(Future<T> Function() work) {
    final result = _fileWork.then((_) => work());
    _fileWork = result.then<void>((_) {}, onError: (Object _) {});
    return result;
  }

  /// At most this many adapters are remembered (a PC has one or two).
  static const _adapters = 8;

  /// What was measured is written once this much of it waits (seconds), and
  /// when a session ends.
  static const _saveEvery = 30.0;

  static const _paths = ['hardware', 'cpu'];
  static String _key(String adapter, bool hardwarePath) =>
      '$adapter/${hardwarePath ? _paths[0] : _paths[1]}';

  /// Loads the saved records; a missing or unreadable file means none.
  static Future<void> init(ShowRateSettings store, {String? adapter}) async {
    _fileWork = Future.value();
    _store = store;
    ShowRateSettings.adapter = adapter;
    _measured.clear();
    _writing = const {};
    _unsaved = 0;
    try {
      _stored = _parse(await store._read());
    } catch (_) {
      _stored = {};
    }
  }

  /// Reads the file again: another window may have added records.
  static Future<void> refresh() {
    final store = _store;
    if (store == null) return Future.value();
    return _inTurn(() async {
      try {
        _stored = _parse(await store._read());
      } catch (_) {
        // What was read last stays.
      }
    });
  }

  static ShowRateMemory _all(String key) {
    final at = now();
    var all = (_stored[key] ?? ShowRateMemory()).plus(ShowRateMemory(), at);
    for (final more in [_writing[key], _measured[key]]) {
      if (more != null) all = all.plus(more, at);
    }
    return all;
  }

  /// The rate a new connection on [hardwarePath] is held to, 0 for none.
  static int cap({required bool hardwarePath}) {
    final key = adapter;
    return key == null ? 0 : _all(_key(key, hardwarePath)).cap(now());
  }

  /// This PC's record of [rate] on [hardwarePath], null when it has none.
  static ShowRateRecord? record(int rate, {required bool hardwarePath}) {
    final key = adapter;
    return key == null ? null : _all(_key(key, hardwarePath)).rates[rate];
  }

  /// One judged statistics reading of a stream at [rate].
  static void observe({
    required bool hardwarePath,
    required int rate,
    required double seconds,
    required ShowReading reading,
  }) {
    final key = adapter;
    if (key == null) return;
    final memory = _measured.putIfAbsent(
      _key(key, hardwarePath),
      ShowRateMemory.new,
    );
    final before = memory.rates[rate]?.seconds ?? 0;
    memory.add(rate, seconds, reading, now());
    if ((memory.rates[rate]?.seconds ?? 0) == before) return;
    _unsaved += seconds;
    if (_unsaved >= _saveEvery) remember();
  }

  /// Adds what this process measured to the file's records (best effort).
  static Future<void> remember() {
    final running = _saving;
    if (running != null) {
      return running.then(
        (_) => _measured.isEmpty ? _saving ?? Future<void>.value() : remember(),
      );
    }
    final store = _store;
    if (store == null || _measured.isEmpty) return Future.value();
    _unsaved = 0;
    final taken = Map<String, ShowRateMemory>.of(_measured);
    _measured.clear();
    _writing = taken;
    return _saving = _inTurn(() async {
      try {
        final at = now();
        Object? had;
        try {
          had = await store._read();
        } on FormatException {
          // Damaged for good: replaced by what this window measured. A file
          // that cannot be opened is left alone (the catch below).
        }
        final stored = _parse(had);
        taken.forEach((key, mine) {
          // Written last, so the adapters kept are the ones used last.
          final had = stored.remove(key) ?? ShowRateMemory();
          stored[key] = had.plus(mine, at);
        });
        // What was not added to for too long goes, in every adapter's records.
        stored.updateAll((_, memory) => memory.plus(ShowRateMemory(), at));
        stored.removeWhere((_, memory) => memory.isEmpty);
        while (_adaptersOf(stored).length > _adapters) {
          final first = _adapterOf(stored.keys.first);
          stored.removeWhere((key, _) => _adapterOf(key) == first);
        }
        await store._write(stored);
        _stored = stored;
      } catch (_) {
        // What was measured stays for the next save.
        final at = now();
        taken.forEach((key, mine) {
          final later = _measured[key];
          _measured[key] = later == null ? mine : mine.plus(later, at);
        });
      } finally {
        _writing = const {};
        _saving = null;
      }
    });
  }

  static String _adapterOf(String key) => key.substring(0, key.indexOf('/'));
  static Set<String> _adaptersOf(Map<String, ShowRateMemory> records) => {
    for (final key in records.keys) _adapterOf(key),
  };

  /// How often a file that reads damaged or cannot be opened is read again,
  /// and how long apart: another window that writes it holds it for a moment.
  static const _readTries = 4;
  static const _readAgain = Duration(milliseconds: 40);

  /// The file's contents; null when there is no file. Throws
  /// [FormatException] for a file that stays damaged (bytes that are no
  /// text too) and [FileSystemException] for one that cannot be read.
  Future<Object?> _read() async {
    for (var attempt = 1; ; attempt++) {
      try {
        return jsonDecode(
          utf8.decode(await file.readAsBytes(), allowMalformed: true),
        );
      } on PathNotFoundException {
        return null;
      } on FileSystemException {
        if (attempt == _readTries) rethrow;
      } on FormatException {
        if (attempt == _readTries) rethrow;
      }
      await Future<void>.delayed(_readAgain);
    }
  }

  static final _adapterKey = RegExp(r'^[0-9a-f]{4}:[0-9a-f]{4}$');

  /// The file's records by "adapter/path", in the file's order.
  static Map<String, ShowRateMemory> _parse(Object? value) {
    final stored = value is Map ? value['shows'] : null;
    final records = <String, ShowRateMemory>{};
    if (stored is! Map) return records;
    var adapters = 0;
    for (final entry in stored.entries) {
      final key = entry.key, paths = entry.value;
      if (key is! String || !_adapterKey.hasMatch(key) || paths is! Map) {
        continue;
      }
      if (adapters == _adapters) break;
      adapters++;
      for (final path in _paths) {
        final memory = ShowRateMemory.parse(paths[path]);
        if (!memory.isEmpty) records['$key/$path'] = memory;
      }
    }
    return records;
  }

  Future<void> _write(Map<String, ShowRateMemory> records) {
    final shows = <String, Map<String, Object>>{};
    records.forEach((key, memory) {
      if (memory.isEmpty) return;
      final slash = key.indexOf('/');
      shows.putIfAbsent(key.substring(0, slash), () => {})[key.substring(
            slash + 1,
          )] =
          memory.toJson();
    });
    return _replace(jsonEncode({'shows': shows}));
  }

  /// This window's own name for the file it writes beside the records: two
  /// windows that save at once do not write into each other's.
  static final _mine = '$pid-${Random().nextInt(1 << 32).toRadixString(16)}';

  /// Whole or not at all: the text goes to a file beside this one, which then
  /// takes its place, so a window that ends while it writes leaves the records
  /// as they were. A text that cannot be written there (a full disk) leaves
  /// them too. Only where the place cannot be taken (the file is held open)
  /// is the file written as it is.
  Future<void> _replace(String text) async {
    final beside = File('${file.path}.$_mine.new');
    try {
      await writeUserDataFile(beside, text);
    } on FileSystemException {
      await _drop(beside);
      rethrow;
    }
    try {
      requirePlainUserDataPath(file.path);
      await beside.rename(file.path);
    } on FileSystemException {
      try {
        await writeUserDataFile(file, text);
      } finally {
        await _drop(beside);
      }
    }
  }

  static Future<void> _drop(File beside) async {
    try {
      await beside.delete();
    } on FileSystemException {
      // Not there, or not ours to remove.
    }
  }
}
