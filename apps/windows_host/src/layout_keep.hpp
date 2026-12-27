#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <utility>
namespace host {
// layout-keep-v1. While a stream runs, its outputs are the only displays that are on, and "0" is the primary (display_v2.hpp).
// Windows can lay its displays out again by itself: a moment after the stream's own change of the size was confirmed, or when a
// monitor is switched on, off or plugged in. The stream's output is off then, or it lies beside a display that came on. Until Host
// 1.1.107 nothing put the layout back: a stream that was just starting ended at once (hostAction 200 stage 219 error 14, 0-8 ms
// after the resize said ok: GitHub 51970489004 and 52012070314, 52012073189, 52012076275, quick window sizes on Windows
// Server 2022), and a running one after captureFollowSettle.
//
// The session worker gives its capture thread a keeper: it puts back the layout that the last change had verified
// (DisplaySessionV2::reapply), and the capture is made again on the same outputs. The session, the picture's size and
// the saved original stay. An application's own mode change is not taken back: the capture follows it (capture_follow.hpp).
//
// A display that comes on beside the outputs takes nothing from the picture, but a window can land on it, where no client
// sees it. It is switched off as well, with a short wait, and is left on when it does not go off or keeps coming back.
enum class LayoutKept : uint32_t {
  none = 0,     // no keeper, or no layout of a stream to keep
  right = 1,    // Windows shows the layout already (GDI may say so a moment later)
  again = 2,    // Windows had changed it; it is back
  refused = 3,  // the desktop cannot be changed now (locked, the secure desktop, another session in front)
  failed = 4,   // Windows did not take it, or not in time
};
// What the capture finds in the place of the stream's outputs (ownedOutputsPlace, capture_follow.hpp).
enum class OwnedPlace : uint32_t {
  held = 0,    // they are in it, and no other display is on
  beside = 1,  // they are in it, with another display on beside them
  taken = 2,   // one is off, moved away from the origin, or lies under another display
};
// Puts the stream's layout back, on the thread that asks. Returns early once the given function says that the stream stops.
using LayoutKeeper = std::function<LayoutKept(const std::function<bool()>&)>;
inline constexpr std::chrono::milliseconds layoutKeepLimit{2500};  // one put-back
inline constexpr unsigned layoutKeepFailures = 3;                  // failed in a row: the wait goes on as without a keeper
inline constexpr size_t layoutKeepPerMinute = 20;                  // something keeps changing the displays: likewise
// How much of the keeper's time a wait gives the outputs back (Look::asked). A stream without video for 15 s is ended by the
// service, so a wait stays under it: 8 s to settle (captureFollowSettle), these, and one put-back that began before the end.
inline constexpr std::chrono::milliseconds layoutKeepAllowance{4000};
// A display beside the outputs: one put-back in a wait, as long as this, and then three looks; so many in ten minutes; and then, or
// when it did not go off, it is left on for ten minutes.
inline constexpr std::chrono::milliseconds layoutBesideLimit{1000};
inline constexpr unsigned layoutBesideLooks = 3;
inline constexpr size_t layoutBesideTimes = 3;
inline constexpr std::chrono::minutes layoutBesideRest{10};
// Where a wait began: hostAction 200 stage 260 (worker stage 60), error = LayoutKept of the last ask | place << 4 |
// asks << 8 (255 at most) | ms << 16 (65535 at most) from the first look that found the place taken to the end of the wait.
// 8 is added to the place when only a display beside the outputs was to go off.
inline constexpr uint32_t layoutKeepRecordStage = 60;
enum class LayoutPlace : uint32_t {start = 1, running = 2, resumed = 3};
// hostAction 200 stage 263 (worker stage 63): a change of the stream found a display on that its snapshot does not name
// (DisplaySessionV2::see), error = how many so far. The service needs it when the stream ends locked (ServiceBridge::leftLayout).
inline constexpr uint32_t displayArrivedStage = 63;
inline uint32_t layoutKeepRecord(LayoutKept last, LayoutPlace place, unsigned asks, std::chrono::milliseconds took, bool beside = false) noexcept {
  return uint32_t(last) | (uint32_t(place) | (beside ? 8u : 0u)) << 4 | std::min(asks, 255u) << 8 | uint32_t(std::clamp<int64_t>(took.count(), 0, 65535)) << 16;
}
inline bool layoutKeepRecordOk(uint32_t error) noexcept {
  const auto last = LayoutKept(error & 0xfu); return last == LayoutKept::right || last == LayoutKept::again;
}
class LayoutKeep {
 public:
  using Clock = std::chrono::steady_clock;
  using Record = std::function<void(uint32_t)>;
  LayoutKeep() = default;
  explicit LayoutKeep(LayoutKeeper keeper, Record record = {}, std::function<Clock::time_point()> now = [] { return Clock::now(); })
      : keeper_(std::move(keeper)), record_(std::move(record)), now_(std::move(now)) {}
  LayoutKeep(const LayoutKeep&) = delete; LayoutKeep& operator=(const LayoutKeep&) = delete;
  bool keeps() const { return bool(keeper_); }
  // Whether the outputs are to be the only displays now. The topology watch reports a display beside them then; asked where a watch
  // begins, on the thread that asks the keeper.
  bool alone() const { return keeper_ && now_() >= leftUntil_; }
  // One wait for the outputs to be in their place. Written down when it ends, if the keeper was asked in it.
  class Look {
   public:
    Look(LayoutKeep& owner, LayoutPlace place, std::function<bool()> stop) : owner_(owner), place_(place), stop_(std::move(stop)) {}
    ~Look() {
      if ((!asks_ && !beside_) || !owner_.record_) return;
      try { owner_.record_(layoutKeepRecord(last_, place_, asks_ ? asks_ : 1, std::chrono::duration_cast<std::chrono::milliseconds>(owner_.now_() - began_), !asks_)); } catch (...) {}
    }
    Look(const Look&) = delete; Look& operator=(const Look&) = delete;
    // One look at the monitors. True: the layout was asked for just now, so the outputs are looked at again before anything
    // follows them. False: take them as they are.
    bool hold(OwnedPlace place) {
      if (place == OwnedPlace::held || gaveUp_ || !owner_.keeper_) return false;
      const auto from = owner_.now_();
      if (place == OwnedPlace::beside) return holdBeside(from);
      if (owner_.spent(from)) { gaveUp_ = true; return false; }
      if (!asks_++) began_ = from;
      try { last_ = owner_.keeper_(stop_); } catch (...) { last_ = LayoutKept::failed; }
      const auto to = owner_.now_(); asked_ += to - from;
      if (last_ == LayoutKept::again) owner_.again_.push_back(to);
      failures_ = last_ == LayoutKept::failed ? failures_ + 1 : 0;
      if (last_ == LayoutKept::none) { --asks_; gaveUp_ = true; return false; }  // nothing to keep: as without a keeper
      if (failures_ >= layoutKeepFailures) { gaveUp_ = true; return false; }
      return true;
    }
    // How often the layout was asked for in this wait. A capture made before the last of them is not to be trusted: its display
    // may have been away in between.
    unsigned asks() const { return asks_; }
    bool lost() const { return asks_ != 0; }
    // The desktop cannot be changed now (a UAC prompt, a lock): waiting on does not bring the outputs back.
    bool refused() const { return asks_ && last_ == LayoutKept::refused; }
    // The time spent in the keeper, which is not the outputs' to settle in (one Windows display change can take 10 s), as far
    // as a stream may stand still (layoutKeepAllowance).
    Clock::duration asked() const { return std::min<Clock::duration>(asked_, layoutKeepAllowance); }
   private:
    // The picture goes on whatever comes of it, so nothing here counts as lost or as a failure of the layout.
    bool holdBeside(Clock::time_point from) {
      if (from < owner_.leftUntil_) return false;
      if (beside_) {  // Windows' lists may name it for a moment after it went off
        if (looks_++ < layoutBesideLooks) return true;
        last_ = asks_ ? last_ : LayoutKept::failed; owner_.leftUntil_ = from + layoutBesideRest; return false;
      }
      beside_ = true; if (!asks_) began_ = from;
      LayoutKept kept = LayoutKept::failed;
      try { kept = owner_.keeper_([&] { return (stop_ && stop_()) || owner_.now_() - from >= layoutBesideLimit; }); } catch (...) {}
      const auto to = owner_.now_(); asked_ += to - from;
      if (!asks_) last_ = kept;
      if (kept != LayoutKept::again && kept != LayoutKept::right) { owner_.leftUntil_ = to + layoutBesideRest; return false; }
      if (kept == LayoutKept::again && owner_.besideOften(to)) owner_.leftUntil_ = to + layoutBesideRest;  // the next time it stays
      return true;
    }
    LayoutKeep& owner_; LayoutPlace place_; std::function<bool()> stop_;
    LayoutKept last_ = LayoutKept::none; unsigned asks_ = 0, failures_ = 0, looks_ = 0; bool gaveUp_ = false, beside_ = false;
    Clock::time_point began_{}; Clock::duration asked_{};
  };
 private:
  bool spent(Clock::time_point now) {
    while (!again_.empty() && now - again_.front() > std::chrono::minutes(1)) again_.pop_front();
    return again_.size() >= layoutKeepPerMinute;
  }
  bool besideOften(Clock::time_point now) {
    while (!besides_.empty() && now - besides_.front() > layoutBesideRest) besides_.pop_front();
    besides_.push_back(now); return besides_.size() >= layoutBesideTimes;
  }
  LayoutKeeper keeper_; Record record_; std::function<Clock::time_point()> now_ = [] { return Clock::now(); };
  std::deque<Clock::time_point> again_;    // the put-backs of the last minute, over every wait of this stream
  std::deque<Clock::time_point> besides_;  // displays beside the outputs switched off in the last ten minutes
  Clock::time_point leftUntil_{};          // until then a display beside the outputs is left on
};
// A change waits until the capture sees what it has just verified (service.hpp, displayV2Capture). Once Windows has laid its displays
// out again there is nothing to wait for: two readings that say so, at least `apart` from each other (one may fall
// between two steps of Windows), end the wait, and the change is planned again then, not 2.5 s later (GitHub 52012070314: three drags of
// a window edge in a row took 3.3 s). Asked only in a wait that is already longer than usual.
class LayoutGone {
 public:
  using Clock = std::chrono::steady_clock;
  explicit LayoutGone(std::function<std::optional<bool>()> stands, Clock::time_point began = Clock::now(), std::chrono::milliseconds first = std::chrono::milliseconds(200),
                      std::chrono::milliseconds every = std::chrono::milliseconds(50), std::chrono::milliseconds apart = std::chrono::milliseconds(100))
      : stands_(std::move(stands)), next_(began + first), every_(every), apart_(apart) {}
  bool operator()(Clock::time_point now = Clock::now()) {
    if (now < next_) return false;
    next_ = now + every_;
    const auto stands = stands_();
    if (!stands || *stands) { since_.reset(); return false; }
    if (!since_) since_ = now;
    return now - *since_ >= apart_;
  }
 private:
  std::function<std::optional<bool>()> stands_; Clock::time_point next_; std::chrono::milliseconds every_, apart_;
  std::optional<Clock::time_point> since_;
};
}
