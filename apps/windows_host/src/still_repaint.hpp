#pragma once
// still-repaint-v1: a desktop that is drawn again and again without changing is read less often.
//
// Some programs draw their whole window 30 to 60 times a second although nothing in it changes. Windows hands
// every one of those frames to the capture, and where no GPU makes the picture each of them is read back,
// converted and compared by the CPU before it turns out to be the picture the client already has. Field
// 2026-12-19, 2688x1340 on a desktop without a GPU: 31 to 49 such frames a second at 20 to 27 ms each, with one
// to three pictures a second to send. One core was busy for nothing, for 36 of 120 minutes, and it is the same
// processor the user's programs run on.
//
// So after `quiet` in which new frames kept coming, none of them changed the picture and nothing was sent but the
// once-a-second refresh, the capture loop rests: it takes one frame every `rest` instead of each one. The first
// tick that finds a change, sends something (a refinement, a lossless tile, a key frame) or follows an injected
// input ends the rest, and every frame is taken again. A key, the mouse or a finger wakes the loop at once and keeps
// it awake for `quiet`, so what it changes within that time is never late. A change nobody asked for (a line of output, a gamepad's
// first move) shows at most `rest` later, and the ones after it at the full rate. Anything that changes the picture
// four times a second or more never rests.
//
// A resting loop still takes every frame out of the capture's pool and keeps the newest one unread
// (Capture::holdFrames). The pool has two buffers; left full, the next tick would find only old frames in it and
// show a change one `rest` later still.
//
// Only frames that cost the CPU `costlyMs` or more on average rest. A desktop with a GPU reads a picture in 2 to
// 4 ms and is left as it was, and a GPU picture (gpu_capture.hpp) is never counted. Standard C++ only.
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace host {
class StillRepaint {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds quiet{250};  // this long without a change, a packet or an input
  static constexpr std::chrono::milliseconds rest{66};    // then one frame this often
  static constexpr std::chrono::milliseconds lull{150};   // no new frame for this long after the last one's work: the repainting ended
  static inline double costlyMs = 5;                      // average work of the frames that changed nothing (tests alone set another)
  static constexpr uint32_t measured = 5;                 // at least this many of them

  // One capture tick that began at `began`. fresh: it took a new frame of the desktop. busy: the picture changed,
  // or something other than the once-a-second refresh was sent. workMs: what the tick cost the CPU.
  void tick(Clock::time_point began, bool fresh, bool busy, double workMs) {
    if (busy) { wake(began); return; }
    if (frames_ && began - worked_ > lull) wake(began);
    if (fresh) {
      if (!frames_) since_ = std::max(since_, began);
      ++frames_; workMs_ += std::max(0.0, workMs);
      worked_ = began + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(std::max(0.0, workMs)));
    }
  }
  // An input was injected, or the picture is another one (a new capture): every frame counts again from `now`.
  void wake(Clock::time_point now) { since_ = now; frames_ = 0; workMs_ = 0; }
  // When a resting loop starts the next tick, after one that began at `began` and ended at `ended`: `rest` after its
  // beginning, and where a tick takes longer than that, half of `rest` after its end.
  static Clock::time_point until(Clock::time_point began, Clock::time_point ended) { return std::max(began + rest, ended + rest / 2); }
  // Whether the next tick waits (`until`) after the one that began at `began`.
  bool resting(Clock::time_point began) const {
    return frames_ >= measured && began - since_ >= quiet && workMs_ / frames_ >= costlyMs;
  }

 private:
  Clock::time_point since_{}, worked_{};  // worked_: the end of the last new frame's work
  uint32_t frames_ = 0;
  double workMs_ = 0;
};
}  // namespace host
