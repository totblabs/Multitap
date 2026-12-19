import 'dart:convert';
import 'dart:io';

import 'package:crypto/crypto.dart';

import 'session_access.dart';
import 'user_data_path.dart';

/// own-sign-in-v1: an app that was updated, ended or cut off leaves its
/// sign-in on the server, and the next start was asked whether to end
/// "another" sign-in: its own. This remembers when this device last signed in
/// (the server's clock, sent with every sign-in). Where the only sign-in the
/// server names began at that very moment, it is this device's, nobody is
/// using it, and there is nothing to ask.
///
/// It decides about a question of this app, never about access: the password
/// (and the second factor) were verified before the server names anything, and
/// the server replaces the same sign-in either way.
///
/// Kept as `hash:milliseconds` entries, newest first. The hash covers the
/// server and the account, so neither is written down here. [maximumEntries]
/// fit the 128 characters of an Android preference.
class OwnSignIn {
  OwnSignIn({
    required Future<String?> Function() read,
    required Future<void> Function(String value) write,
  }) : _read = read,
       _write = write;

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
  );

  final Future<String?> Function() _read;
  final Future<void> Function(String value) _write;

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
  /// A copy that cannot be written only means the next start asks.
  Future<void> remember(Uri origin, String username, DateTime? at) =>
      _ordered(() async {
        final key = _key(origin, username);
        final kept = [
          if (at != null) (key, at.millisecondsSinceEpoch),
          for (final entry in await _load())
            if (entry.$1 != key) entry,
        ].take(maximumEntries).toList();
        _entries = kept;
        try {
          await _write(kept.map((entry) => '${entry.$1}:${entry.$2}').join(','));
        } catch (_) {}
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
        return late >= 0 && late <= tolerance.inMilliseconds;
      }
      return false;
    });
  }
}
