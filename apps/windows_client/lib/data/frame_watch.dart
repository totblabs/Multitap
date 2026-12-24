import 'dart:ui' show FramePhase, FrameTiming;

import 'package:flutter/scheduler.dart';

/// show-rate-v1: what Flutter's own frames cost in this window, as the engine
/// reports them (a frame that only shows a new stream picture is reported
/// like any other). The engine hands the timings over about once a second,
/// so a reading holds the frames reported since the last one, not exactly
/// the frames drawn since.
///
/// Record only: nothing decides on these. They say why a PC shows fewer
/// pictures than arrive: the raster time is the drawing and the hand-over to
/// the screen, the span runs from the frame's start to its end.
class FrameTally {
  int frames = 0;

  /// Raster thread time (drawing and presenting), summed and longest, in
  /// microseconds; and the same for the whole frame (its start to its end).
  int rasterUs = 0, rasterMaxUs = 0, spanUs = 0, spanMaxUs = 0;

  void add(FrameTiming timing) {
    final raster = timing.rasterDuration.inMicroseconds;
    final span =
        timing.timestampInMicroseconds(FramePhase.rasterFinish) -
        timing.timestampInMicroseconds(FramePhase.vsyncStart);
    // A time out of order (a frame the engine dropped half way) is no cost.
    if (raster < 0 || span < 0 || raster > _longest || span > _longest) return;
    frames++;
    rasterUs += raster;
    spanUs += span;
    if (raster > rasterMaxUs) rasterMaxUs = raster;
    if (span > spanMaxUs) spanMaxUs = span;
  }

  static const _longest = 60000000;

  /// What was reported since the last take.
  FrameTally take() {
    final taken = FrameTally()
      ..frames = frames
      ..rasterUs = rasterUs
      ..rasterMaxUs = rasterMaxUs
      ..spanUs = spanUs
      ..spanMaxUs = spanMaxUs;
    frames = rasterUs = rasterMaxUs = spanUs = spanMaxUs = 0;
    return taken;
  }
}

/// Feeds every open [FrameTally] of this process (a session window has one
/// session; the launcher's sessions each read their own).
class FrameWatch {
  static final _open = <FrameTally>{};
  static bool _listening = false;

  static void _report(List<FrameTiming> timings) {
    for (final tally in _open) {
      for (final timing in timings) {
        tally.add(timing);
      }
    }
  }

  /// A tally that counts from now; null where Flutter runs no frames (a test
  /// without a binding).
  static FrameTally? open() {
    if (!_listening) {
      try {
        SchedulerBinding.instance.addTimingsCallback(_report);
        _listening = true;
      } catch (_) {
        return null;
      }
    }
    final tally = FrameTally();
    _open.add(tally);
    return tally;
  }

  static void close(FrameTally? tally) {
    if (tally == null) return;
    _open.remove(tally);
    if (_open.isEmpty && _listening) {
      try {
        SchedulerBinding.instance.removeTimingsCallback(_report);
      } catch (_) {
        // The binding went first.
      }
      _listening = false;
    }
  }
}
