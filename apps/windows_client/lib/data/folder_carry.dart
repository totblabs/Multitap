import 'drive_session.dart';
import 'remote_session.dart';

/// folders-return-v1: the shared folders of one window across its
/// connections. A window that connects again (다시 연결, a network that was
/// away, a new quality or screen mode) gets a new session, and what the
/// person had shared goes on in it ([DriveSession.goOnFrom]). It is held in
/// the window's memory only and ends when another account took the desktop,
/// when the sharing had ended for a reason of its own, and when the new
/// session has none.
class FolderCarry {
  DriveSession? _from;
  bool _ended = false;

  /// [session] is over and its window connects again. [said]: the window
  /// already said why its sharing ended.
  void leave(RemoteSession? session, {bool said = false}) {
    if (session == null) return;
    // One that ended before its first picture had no folder channel: what
    // waited for it waits for the next one.
    final drive = session.drive;
    if (drive != null) _from = drive.sharesAtEnd.isEmpty ? null : drive;
    final from = _from;
    if (from == null || (from.endedWithStream && !session.takenByOther)) return;
    _from = null;
    _ended = _ended || !said;
  }

  /// The window's next session, before it starts. Another account may have
  /// had the desktop without this window seeing it: its network was away, or
  /// the person took the desktop back. The server says so.
  void enter(RemoteSession session) {
    if (_from != null && session.connection.otherAccountLast) {
      _from = null;
      _ended = true;
    }
    session.driveBefore = _from;
  }

  /// Whether what was shared did not come along: true once, when the picture
  /// is back.
  bool settle(RemoteSession? session) {
    if (session == null || session.closed || !session.channelsOpened) {
      return false;
    }
    final ended = _ended || (_from != null && !session.foldersGoOn);
    _from = null;
    _ended = false;
    return ended;
  }
}
