#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// The frame rate a desktop's changed pictures really come at, for the encoder's budget.
//
// A stream is paced at the rate its client's screen shows (up to 240 a second), and the encoder is
// told that rate (Encoder::setFrameRate): it budgets one frame's share of the target for each frame,
// with a one-frame VBV. Some desktops never deliver changed pictures that fast. A virtual GPU with a
// frame rate limiter composes 60 a second whatever the display mode says (measured on an NVIDIA
// P40-2Q: a program that presents without waiting got exactly 60.0 presents a second, and 360
// statistics windows of streams paced at 113 showed at most 60.5 captured a second). Told 113 and
// given 60, the encoder spends half its target while the picture moves (measured there at 1920x1080,
// opened at 120 and given 60 a second: 9.4 of 20 Mbps told nothing, 18.6 told 60; the frames twice
// as large).
//
// So the encoder is told a lower rate once the stream itself has shown one: after `busyWindows`
// seconds in which changed pictures were submitted at `busyFrames` or more a second, and never
// faster than a standard rate allows. Faster is measured two ways: the most changed pictures in any
// one second (a tenth above the rate is still that rate), and any run of `runFrames` of them closer
// together than four fifths of the rate's period on average. What was seen once stays seen for the
// stream: a desktop that showed 120 a second for a tenth of a second is budgeted for 120 from then
// on, as before this rule. Until the busy seconds are there, and for a desktop that delivers what it
// is paced at, nothing changes.
//
// The times are those of changed pictures the loop submitted to the encoder (one a tick at most), not
// the capture's arrival callbacks: several callbacks may be delivered together after a busy moment,
// ticks are never closer than the pacing allows. A cursor drawn into the picture changes it at the
// tick rate, and then the encoder really gets that many frames: the rate stays the paced one.
namespace host {
inline constexpr int arrivalFrameRates[] = {60, 75, 90, 120, 144, 165, 240};
inline constexpr uint64_t arrivalWindowUs = 1000000;
inline constexpr uint32_t arrivalBusyWindows = 3, arrivalBusyFrames = 45;
inline constexpr size_t arrivalRunFrames = 8;
// hostAction 200 stage 254, once the stream has shown its rate and each time that rate rises (seven times a
// stream at most): error = the rate the encoder is told | the paced rate << 8 | most changed pictures in a
// second << 16 | fastest run << 24 (each at most 255). An observation.
inline constexpr uint32_t arrivalRateRecordStage = 54;

class ArrivalFrameRate {
 public:
  // A changed picture was submitted to the encoder at `nowUs` (the stream's clock, never going back).
  void changed(uint64_t nowUs) {
    if (!window_ || nowUs - *window_ >= arrivalWindowUs) {
      if (window_) { peak_ = std::max(peak_, count_); if (count_ >= arrivalBusyFrames) ++busy_; }
      window_ = nowUs; count_ = 0;
    }
    ++count_;
    run_[at_] = nowUs; at_ = (at_ + 1) % arrivalRunFrames; if (held_ < arrivalRunFrames) ++held_;
    if (held_ == arrivalRunFrames) {
      // `at_` now names the oldest of the run.
      const uint64_t span = nowUs - run_[at_];
      if (span) fastest_ = std::max(fastest_, uint32_t(std::min<uint64_t>((arrivalRunFrames - 1) * 1000000 / span, 1000)));
    }
  }
  // The most changed pictures in one finished second, and the rate of the fastest run (0: no run yet).
  uint32_t peak() const { return peak_; }
  uint32_t fastest() const { return fastest_; }
  bool shown() const { return busy_ >= arrivalBusyWindows; }
  // The lowest standard rate that holds everything seen so far.
  int ceiling() const {
    for (const int rate : arrivalFrameRates) if (peak_ * 10 <= uint32_t(rate) * 11 && fastest_ * 4 <= uint32_t(rate) * 5) return rate;
    return 240;
  }
  // The rate the encoder budgets frames for, of a stream paced at `paced`.
  int rate(int paced) const { return shown() ? std::min(paced, ceiling()) : paced; }
  // The record of the rate this stream has shown (see arrivalRateRecordStage): once for each value.
  std::optional<uint32_t> record(int told, int paced) {
    const int state = shown() ? ceiling() : 0;
    if (state == recorded_) return {};
    recorded_ = state;
    return uint32_t(std::clamp(told, 0, 255)) | uint32_t(std::clamp(paced, 0, 255)) << 8 | std::min<uint32_t>(peak_, 255) << 16 | std::min<uint32_t>(fastest_, 255) << 24;
  }
 private:
  std::optional<uint64_t> window_;
  uint32_t count_ = 0, peak_ = 0, busy_ = 0, fastest_ = 0;
  std::array<uint64_t, arrivalRunFrames> run_{};
  size_t at_ = 0, held_ = 0;
  int recorded_ = 0;
};
}
