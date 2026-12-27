import 'dart:convert';
import 'dart:io';

import 'user_data_path.dart';

/// How the session bar was left: 툴바 열어 두기, and how far its handle was
/// moved from the middle of the top edge ([place], logical pixels, to the
/// right when positive).
class SessionBarPreference {
  const SessionBarPreference({this.pinned = false, this.place = 0});
  final bool pinned;
  final double place;
}

/// The session bar of one account on one server, for its next connection.
abstract interface class SessionBarMemory {
  Future<SessionBarPreference> load();

  /// Changes only what is given: the other one may have been changed in
  /// another desktop's window since this one read it.
  Future<void> save({bool? pinned, double? place});
}

/// Optional capability; existing LauncherMemory implementers need no new API.
abstract interface class SessionBarMemoryProvider {
  /// [accountKey] is the guide's (session_guide_memory.dart): one for each
  /// account and server, with neither in it. Null without one: nothing is
  /// kept then.
  SessionBarMemory? sessionBar(String? accountKey);
}

class ProcessSessionBarMemory implements SessionBarMemory {
  var _left = const SessionBarPreference();
  @override
  Future<SessionBarPreference> load() async => _left;
  @override
  Future<void> save({bool? pinned, double? place}) async {
    _left = SessionBarPreference(
      pinned: pinned ?? _left.pinned,
      place: place ?? _left.place,
    );
  }
}

/// One tiny plain file per account key, as for 사용안내: each session window
/// is an engine of its own, and the launcher writes its own file as a whole.
class FileSessionBarMemory implements SessionBarMemory {
  FileSessionBarMemory(this.file);
  final File file;

  Future<Map<String, Object?>> _read() async {
    try {
      final value = jsonDecode(await file.readAsString());
      return value is Map ? value.cast<String, Object?>() : {};
    } on FileSystemException {
      return {};
    } on FormatException {
      return {};
    }
  }

  @override
  Future<SessionBarPreference> load() async {
    final value = await _read();
    final place = value['place'];
    return SessionBarPreference(
      pinned: value['pinned'] == true,
      place: place is num && place.isFinite ? place.toDouble() : 0,
    );
  }

  @override
  Future<void> save({bool? pinned, double? place}) async {
    final left = {...await _read(), 'pinned': ?pinned, 'place': ?place};
    await writeUserDataFile(file, jsonEncode(left));
  }
}
