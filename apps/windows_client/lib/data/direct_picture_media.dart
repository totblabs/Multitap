import 'dart:typed_data';

/// The picture's place in the window, in physical pixels.
typedef DirectPlace = ({int left, int top, int width, int height});

/// The session toolbar as it lies over the picture: premultiplied RGBA
/// and its place in the picture.
typedef DirectGripImage = ({
  Uint8List rgba,
  int width,
  int height,
  int left,
  int top,
});

/// What went straight to Windows since the last reading (the runner's statistics
/// count from the window's beginning).
typedef DirectPictureTick = ({
  /// Pictures shown that way.
  int frames,

  /// Times it began, and times Flutter did not draw in time at the end of it.
  int entered,
  int late,

  /// Why Flutter draws the pictures after a failure, and at which step
  /// (direct_picture.h). Gone once they are shown that way again, after a
  /// graphics card that went away; until app 1.1.103 every failure was for the
  /// window's life, and so were these.
  int? failure,
  int? step,
});

/// One for each window: another connection in it goes on with the same counts.
class DirectPictureTally {
  static final window = DirectPictureTally();
  int _frames = 0, _entered = 0, _late = 0;

  /// Null from a runner without it.
  DirectPictureTick? take(Map<String, dynamic> stats) {
    final frames = stats['directFrames'], entered = stats['directEntered'];
    final late = stats['directLate'], failure = stats['directFailure'];
    final step = stats['directStep'];
    if (frames is! int || entered is! int || late is! int) return null;
    // (Another runner counts from zero.)
    int since(int now, int before) => now >= before ? now - before : now;
    final tick = (
      frames: since(frames, _frames),
      entered: since(entered, _entered),
      late: since(late, _late),
      failure: failure is int && failure > 0 ? failure : null,
      step: step is int && step > 0 ? step : null,
    );
    _frames = frames;
    _entered = entered;
    _late = late;
    return tick;
  }
}

/// direct-present-v1: a media engine that can hand its pictures straight to
/// Windows, past Flutter (windows/runner/direct_picture.h).
///
/// Before it starts another engine it has Flutter show the pictures again
/// itself, and waits for that: while an engine starts, the window draws nothing.
abstract interface class DirectPictureMedia {
  /// From now on, at [place], with [grip] over it. False: this window cannot,
  /// and is not to be asked again. Pictures of another size than the place stay
  /// with Flutter.
  Future<bool> direct(int texture, DirectPlace place, DirectGripImage? grip);

  /// The toolbar looks different now.
  Future<void> directGrip(DirectGripImage? grip);

  /// Flutter shows the pictures again.
  Future<void> directLeave();
}
