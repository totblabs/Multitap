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
// with a one-frame VBV. Many desktops deliver changed pictures slower than that for long stretches: a
// video or a game at 60 on a stream paced at 120, and a virtual GPU whose frame rate limiter holds
// each program at 60 a second whatever the display mode says (measured on an NVIDIA P40-2Q: a program
// that presents without waiting got exactly 60.0 presents a second; a desktop of several windows gave
// at most 62 changed pictures in any second of thirteen minutes, with one run of eight at 118 a
// second among them). Told 113 and given 60, the encoder spends half its target while the picture
// moves (measured there at 1920x1080, opened at 120 and given 60 a second: 9.4 of 20 Mbps told
// nothing, 18.6 told 60; the frames twice as large), and the bitrate rule, which raises a target only
// when 70 % of it is used, stops raising (udp_rate_loop_test.cpp: a target that stays at its first
// 20 Mbps on a 300 Mbps link, 10.5 Mbps sent).
//
// So the encoder is told a lower rate once the stream itself has shown one: after `busyWindows`
// seconds in which changed pictures were submitted at `busyFrames` or more a second and fewer than
// the pacing allows, and never faster than a standard rate allows. Faster is measured three ways:
// the changed pictures of one busy second and any run of `longRunFrames` of them (a tenth above the
// rate is still that rate), and any run of `runFrames` closer together than four fifths of the
// rate's period on average.
//
// Rising is at once, with the picture that completes such a run: a desktop that goes from 60 to 120
// is followed with its fourth faster picture, one that goes from 60 to 75 with about the eighth.
// Until then the encoder is handed frames faster than it budgets for: 22 ms of the target from 60 to
// 120, 26 ms to 240, 27 ms to 75, and 40 ms at most (60 to 144: told 120 with the fourth picture and
// 144 with the sixteenth). The runs are short for that: with runs of eight and thirty-two a rise from
// 60 to 120 cost 51 ms, and on a link 11 % wider than the target the simulation lost six to thirteen
// times as many datagrams at such rises. A short run also reads two ticks bunched after a late one as
// 75 a second; that costs a few seconds of the higher rate and nothing else.
//
// Falling waits. What was seen is remembered with the next busy second that shows a rate under its
// pacing (the one it came in, if that is one) and forgotten once `recentWindows` further such seconds
// have finished. Only they age it: a desktop that showed 120 and then stood still or was typed on for
// an hour is still budgeted for 120; one that then plays a video at 60 is budgeted for 60 after four
// seconds of it. And the told rate falls no more often than every `arrivalFallEvery` such seconds, so
// a desktop that keeps going faster for a moment is not followed down and up each time (each rise is
// a burst over the budget).
//
// A second whose pictures came as fast as the loop ticked shows no rate under the pacing, whatever
// the desktop could do: it ages nothing, and what it showed is carried to the next second under the
// pacing. While the path's rule or the load paces a stream at 60, a desktop's 120 is not forgotten,
// and it is not met with a budget for 60 when the pacing comes back. Until the first seconds under
// the pacing are there, and for a desktop that delivers what it is paced at, nothing changes.
//
// The times are those of changed pictures the loop submitted to the encoder (one a tick at most), not
// the capture's arrival callbacks: several callbacks may be delivered together after a busy moment,
// ticks are never closer than the pacing allows. A cursor drawn into the picture changes it at the
// tick rate, and then the encoder really gets that many frames: those are seconds at the pacing.
namespace host {
inline constexpr int arrivalFrameRates[] = {60, 75, 90, 120, 144, 165, 240};
inline constexpr uint64_t arrivalWindowUs = 1000000;
inline constexpr uint32_t arrivalBusyWindows = 3, arrivalBusyFrames = 45;
inline constexpr size_t arrivalRunFrames = 4, arrivalLongRunFrames = 16, arrivalRecentWindows = 3;
// Falls of the told rate are this many remembered seconds apart at least (one fall may take as many seconds
// as are remembered to finish).
inline constexpr uint64_t arrivalFallEvery = 10;
// hostAction 200 stage 254, when the stream has shown its rate and each time the rate this rule gives
// changes (a rate under the stream's own pacing, or none): error = the rate the encoder is told | the
// paced rate << 8 | most changed pictures a second << 16 | fastest run of four << 24 (each at most
// 255, each of what is remembered at that moment). The first `arrivalRecordsAtOnce` of a stream are
// written as they happen, later ones no closer than `arrivalRecordEveryUs`. An observation.
inline constexpr uint32_t arrivalRateRecordStage = 54;
inline constexpr uint32_t arrivalRecordsAtOnce = 16;
inline constexpr uint64_t arrivalRecordEveryUs = 300000000;

// The lowest standard rate that holds `sustained` changed pictures a second (a second's count or a
// long run) and a short run at `run` a second.
inline int arrivalCeiling(uint32_t sustained, uint32_t run) {
  for (const int rate : arrivalFrameRates) if (sustained * 10 <= uint32_t(rate) * 11 && run * 4 <= uint32_t(rate) * 5) return rate;
  return 240;
}

class ArrivalFrameRate {
 public:
  // A changed picture was submitted to the encoder at `nowUs` (the stream's clock, never going back) by a
  // loop that ticks `paced` times a second.
  void changed(uint64_t nowUs, int paced) {
    if (!window_ || nowUs - *window_ >= arrivalWindowUs) {
      if (window_ && count_ >= arrivalBusyFrames) remember();
      window_ = nowUs; count_ = 0; slowest_ = paced;
    }
    ++count_; last_ = nowUs; slowest_ = std::min(slowest_, paced);
    times_[at_] = nowUs; at_ = (at_ + 1) % times_.size(); if (held_ < times_.size()) ++held_;
    since_.run = std::max(since_.run, runRate(arrivalRunFrames));
    since_.sustained = std::max(since_.sustained, runRate(arrivalLongRunFrames));
    settle();
  }
  // Of what is remembered: the most changed pictures a second (a busy second's count or a long run),
  // and the rate of the fastest short run (0: none).
  uint32_t peak() const { return seen().sustained; }
  uint32_t fastest() const { return seen().run; }
  bool shown() const { return busy_ >= arrivalBusyWindows; }
  // The lowest standard rate that holds everything remembered, or a higher one it has not been let down from yet.
  int ceiling() const { return ceiling_; }
  // The rate the encoder budgets frames for, of a stream paced at `paced`.
  int rate(int paced) const { return shown() ? std::min(paced, ceiling()) : paced; }
  // The record of what this rule gives the stream (see arrivalRateRecordStage). `paced` may be lowered
  // by the path's rule; the stream's own pacing is the highest it has been.
  std::optional<uint32_t> record(int told, int paced) {
    top_ = std::max(top_, paced);
    const int state = !shown() ? 0 : ceiling() < top_ ? ceiling() : 255;
    if (state == recorded_) return {};
    if (records_ >= arrivalRecordsAtOnce && last_ - recordedAt_ < arrivalRecordEveryUs) return {};
    recorded_ = state; recordedAt_ = last_; if (records_ < arrivalRecordsAtOnce) ++records_;
    const Evidence all = seen();
    return uint32_t(std::clamp(told, 0, 255)) | uint32_t(std::clamp(paced, 0, 255)) << 8 | std::min<uint32_t>(all.sustained, 255) << 16 | std::min<uint32_t>(all.run, 255) << 24;
  }
 private:
  struct Evidence { uint32_t sustained = 0, run = 0; };
  // The rate of the newest `frames` pictures (0: fewer so far).
  uint32_t runRate(size_t frames) const {
    if (held_ < frames) return 0;
    const uint64_t span = last_ - times_[(at_ + times_.size() - frames) % times_.size()];
    return span ? uint32_t(std::min<uint64_t>((frames - 1) * 1000000 / span, 1000)) : 0;
  }
  // A busy second finished. One that shows a rate under its pacing (the slowest the loop ticked at in it) is
  // remembered with everything seen since the one before; any other only adds to what the next one carries.
  void remember() {
    since_.sustained = std::max(since_.sustained, count_);
    if (arrivalCeiling(count_, 0) >= slowest_) return;
    recent_[next_] = since_; next_ = (next_ + 1) % recent_.size(); if (kept_ < recent_.size()) ++kept_;
    since_ = {}; if (busy_ < arrivalBusyWindows) ++busy_;
    ++remembered_;
  }
  // Up at once. Down when the last fall began `arrivalFallEvery` remembered seconds ago or more, or is still
  // finishing (what one moment showed may leave over several seconds).
  void settle() {
    const Evidence all = seen(); const int now = arrivalCeiling(all.sustained, all.run);
    if (now > ceiling_) ceiling_ = now;
    else if (now < ceiling_ && (!fell_ || remembered_ - fellAt_ >= arrivalFallEvery)) { ceiling_ = now; fell_ = true; fellAt_ = remembered_; }
    else if (now < ceiling_ && remembered_ - fellAt_ <= arrivalRecentWindows) ceiling_ = now;
  }
  Evidence seen() const {
    Evidence all = since_;
    for (size_t n = 0; n < kept_; ++n) { all.sustained = std::max(all.sustained, recent_[n].sustained); all.run = std::max(all.run, recent_[n].run); }
    return all;
  }
  std::optional<uint64_t> window_;
  uint32_t count_ = 0, busy_ = 0, records_ = 0;
  std::array<uint64_t, arrivalLongRunFrames> times_{};
  size_t at_ = 0, held_ = 0, next_ = 0, kept_ = 0;
  std::array<Evidence, arrivalRecentWindows> recent_{};
  Evidence since_;
  uint64_t last_ = 0, recordedAt_ = 0, remembered_ = 0, fellAt_ = 0;
  int recorded_ = 0, top_ = 0, slowest_ = 0, ceiling_ = arrivalFrameRates[0];
  bool fell_ = false;
};
}
