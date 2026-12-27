import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart';
import 'package:flutter/foundation.dart' show visibleForTesting;

import 'session_access.dart';
import 'user_data_path.dart';

/// own-sign-in-v1: an app that was updated, ended or cut off leaves its
/// sign-in on the server, and the next start was asked whether to end
/// "another" sign-in: its own. This remembers when this device last signed in
/// (the server's clock, sent with every sign-in). Where the only sign-in the
/// server names began at that very moment, it is this device's, nobody is
/// using it, and there is nothing to ask.
///
/// Nobody: two people's Windows sign-ins can share one Windows account, each
/// with this app running. The one that signed in keeps a lock for as long as
/// it runs ([_claim]); while another holds it, the question is asked.
///
/// It decides about a question of this app, never about access: the password
/// (and the second factor) were verified before the server names anything, and
/// the server replaces the same sign-in either way.
///
/// It also says whether that sign-in was still open when the app closed
/// ([open]): the first start after the app's own update signs in by itself
/// only then, with the remembered password and as far as the server allows an
/// automatic sign-in.
///
/// Kept as `hash:milliseconds` entries, newest first. The hash covers the
/// server and the account, so neither is written down here. [maximumEntries]
/// fit the 128 characters of an Android preference.
class OwnSignIn {
  OwnSignIn({
    required Future<String?> Function() read,
    required Future<void> Function(String value) write,
    Future<bool> Function()? claim,
  }) : _read = read,
       _write = write,
       _claim = claim;

  /// `%LOCALAPPDATA%\Multitap\Client\own-sign-in.txt`
  factory OwnSignIn.windows() {
    final root = Platform.environment['LOCALAPPDATA'];
    if (root == null || root.isEmpty) {
      throw StateError('Windows app data directory is unavailable.');
    }
    return OwnSignIn.file(File('$root/Multitap/Client/own-sign-in.txt'));
  }

  factory OwnSignIn.file(File file) => OwnSignIn(
    read: () async =>
        await file.length() > 256 ? null : await file.readAsString(),
    write: (value) => writeUserDataFile(file, value),
    claim: () => _claimFile(File('${file.path}.lock')),
  );

  final Future<String?> Function() _read;
  final Future<void> Function(String value) _write;

  /// Whether no other run of this app has the sign-in; from then on this one
  /// has it. Null where only one can run (Android).
  final Future<bool> Function()? _claim;

  /// The locks this process holds. Windows lets go of them when it ends,
  /// however it ends.
  static final _claimed = <String, RandomAccessFile>{};

  @visibleForTesting
  static Future<void> release() async {
    for (final file in _claimed.values) {
      await file.close();
    }
    _claimed.clear();
  }

  static Future<bool> _claimFile(File file) async {
    if (_claimed.containsKey(file.path)) return true;
    RandomAccessFile? opened;
    try {
      requirePlainUserDataPath(file.path);
      await file.parent.create(recursive: true);
      requirePlainUserDataPath(file.path);
      opened = await file.open(mode: FileMode.append);
      await opened.lock(FileLock.exclusive, 0, 1);
      _claimed[file.path] = opened;
      return true;
    } catch (_) {
      // Another run has it, or it cannot be known: the question is asked.
      await opened?.close();
      return false;
    }
  }

  static const maximumEntries = 3;

  /// The sign-in and its answer carry the server's clock read moments apart.
  static const tolerance = Duration(seconds: 5);

  static final _entry = RegExp(r'^([0-9a-f]{24}):([0-9]{1,15})$');

  List<(String, int)>? _entries;
  Future<void> _pending = Future<void>.value();

  static String _key(Uri origin, String username) => sha256
      .convert(utf8.encode('${origin.origin.toLowerCase()}\n$username'))
      .toString()
      .substring(0, 24);

  // One at a time: a check never reads past the sign-in before it.
  Future<T> _ordered<T>(Future<T> Function() action) {
    final result = _pending.then((_) => action());
    _pending = result.then<void>((_) {}, onError: (Object _, StackTrace _) {});
    return result;
  }

  Future<List<(String, int)>> _load() async {
    final known = _entries;
    if (known != null) return known;
    String? value;
    try {
      value = await _read();
    } catch (_) {
      // None yet, or unreadable: the question is asked as before.
    }
    return _entries = [
      for (final part in (value ?? '').trim().split(',').take(maximumEntries))
        if (_entry.firstMatch(part) case final match?)
          (match[1]!, int.parse(match[2]!)),
    ];
  }

  /// This device signed in as [username]; [at] is the server's time of it.
  /// A copy that cannot be written only means the next start asks. So does a
  /// sign-in beside another run that has the lock: once that one ended, the
  /// entry would pass this run's sign-in off as nobody's.
  Future<void> remember(Uri origin, String username, DateTime? at) =>
      _ordered(() async {
        final key = _key(origin, username);
        final mine = at != null && (await _claim?.call() ?? true);
        await _keep(
          [
            if (mine) (key, at.millisecondsSinceEpoch),
            for (final entry in await _load())
              if (entry.$1 != key) entry,
          ].take(maximumEntries).toList(),
        );
      });

  Future<void> _keep(List<(String, int)> entries) async {
    _entries = entries;
    try {
      await _write(entries.map((entry) => '${entry.$1}:${entry.$2}').join(','));
    } catch (_) {}
  }

  /// The server has ended the sign-in that was [remember]ed for [at], and the
  /// app goes on. A later one of the same account stays.
  Future<void> forget(Uri origin, String username, DateTime at) =>
      _ordered(() async {
        final ended = (_key(origin, username), at.millisecondsSinceEpoch);
        final known = await _load();
        if (!known.contains(ended)) return;
        await _keep([
          for (final entry in known)
            if (entry != ended) entry,
        ]);
      });

  /// Whether this device's last sign-in as [username] was still open when the
  /// run that made it closed: [remember]ed, not [forget]ed, and no other run
  /// has it.
  Future<bool> open(Uri origin, String username) => _ordered(() async {
    // What is kept is the server's spelling of the ID.
    final key = _key(origin, username.trim().toLowerCase());
    return (await _load()).any((entry) => entry.$1 == key) &&
        (await _claim?.call() ?? true);
  });

  /// Whether [existing], which the server would replace, is this device's
  /// own last sign-in and no other.
  Future<bool> covers(Uri origin, ExistingLoginContext? existing) async {
    if (existing == null || existing.sessions.length != 1) return false;
    return _ordered(() async {
      final key = _key(origin, existing.username);
      for (final (known, at) in await _load()) {
        if (known != key) continue;
        final late =
            at - existing.sessions.single.createdAt.millisecondsSinceEpoch;
        return late >= 0 &&
            late <= tolerance.inMilliseconds &&
            (await _claim?.call() ?? true);
      }
      return false;
    });
  }
}
