/// lock-stream-v1 (docs/remote-session-protocol.md "Lock screen in the
/// stream"): a desktop whose Windows is locked, a local PC or a VM, is
/// connected to like any other. The stream shows Windows' own lock screen, the
/// person unlocks it there and the same stream goes on; a lock during a stream
/// does not end it. A VM has its Console beside it.
const lockStreamProtocol = 'lock-stream-v1';

/// The broker shows the marker where the Host can do it. An earlier
/// broker never does, and refuses the connect field.
bool lockStreamAdvertised(Object? capabilities) =>
    capabilities is Map &&
    capabilities['lockStreamProtocol'] == lockStreamProtocol;

/// Windows is locked there now, and a stream started now shows that.
bool windowsLockedAdvertised(Object? capabilities) =>
    lockStreamAdvertised(capabilities) &&
    (capabilities as Map)['windowsLocked'] == true;

/// What the Host says of its Windows' lock while it streams.
enum WindowsLock {
  /// The picture is the lock screen.
  locked,

  /// Unlocked; its own screens are still coming back.
  unlocked,

  /// The desktop is in the picture again.
  ready,

  /// The desktop is there, its displays could not be set: the stream goes on
  /// in the size it has.
  displayFailed;

  /// Null for a state of a later Host: nothing changes.
  static WindowsLock? parse(Object? state) => switch (state) {
    'locked' => locked,
    'unlocked' => unlocked,
    'ready' => ready,
    'display_failed' => displayFailed,
    _ => null,
  };

  /// Nothing of the desktop's screens can be changed now: no size, no scale.
  /// Movement without a place goes nowhere either, so the mouse lock waits.
  bool get holds => this == locked || this == unlocked;
}
