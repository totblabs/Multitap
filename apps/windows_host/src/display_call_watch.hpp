#pragma once
// display-watch-v1 (hostAction 200, stage 262): the call of Windows that a stream's worker stands in.
//
// Field, 2026-12-27, a PC with a monitor of its own: its stream ended, and the change back to the monitor never came
// back from Windows. The service gave the session worker up after its 15 s, every helper process it started afterwards
// stood still before it had opened its pipe, and Windows did not finish a restart either. The journal ended with the
// speakers' sound given back: nothing said whether the scale, the output's size, the reading of the displays or their
// change had been asked for last.
//
// Each such call is marked while it runs. One that takes `displayCallStandsMs` is recorded while it still stands, by a
// thread that only waits and writes to the worker's pipe, so that it needs nothing of the part of Windows that stands
// still; and once more when the call comes back, with its whole time. A call that comes back sooner writes nothing.
// A stands row without the second one: Windows had not answered by the time the worker was given up.
#include "held_record.hpp"
#include <array>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace host {
// What the worker waits for. The numbers go into the records; never reuse one.
enum class DisplayCall : uint32_t {
  none = 0,
  captureEnd = 1,    // the capture and its encoders end (WGC, the graphics driver)
  clipboardEnd = 2,  // the clipboard's own window and thread end
  speakers = 3,      // the PC's speakers get their sound back
  scaleThread = 4,   // the thread that changes the Windows scale comes to rest
  scaleRead = 5,
  scaleWrite = 6,
  outputs = 7,       // the stream's outputs are read from the service's lease
  desktop = 8,       // whether this desktop may be changed now (locked, a UAC prompt)
  query = 9,         // QueryDisplayConfig
  validate = 10,     // SetDisplayConfig, which only asks
  apply = 11,        // SetDisplayConfig, which changes the displays
  size = 12,         // an output's size, by the service and the display driver
  state = 13,        // the saved state's file
  monitors = 14      // the outputs as Windows shows them to its programs
};
enum class DisplayPhase : uint32_t { start = 0, running = 1, ending = 2 };
inline constexpr uint32_t displayCallStage = 62;
inline constexpr uint32_t displayCallStandsMs = 3000;
// The record's `error`: the call | phase << 5 | came back << 7 | milliseconds << 8.
inline constexpr uint32_t displayCallRecord(DisplayCall call, DisplayPhase phase, bool back, uint64_t ms) noexcept {
  return uint32_t(call) | uint32_t(phase) << 5 | (back ? 0x80u : 0u) | uint32_t(std::min<uint64_t>(ms, 0xffffffu)) << 8;
}
inline constexpr bool displayCallCameBack(uint32_t record) noexcept { return (record & 0x80u) != 0; }

class DisplayCallWatch {
 public:
  using Write = std::function<void(const std::string& session, uint32_t record)>;
  using Now = uint64_t (*)();
  // `now`: milliseconds of what Windows was awake, so that a PC that slept is no call that stood.
  explicit DisplayCallWatch(Write write, uint32_t standsMs = displayCallStandsMs, Now now = awakeMillis)
      : write_(std::move(write)), standsMs_(standsMs), now_(now) {}
  ~DisplayCallWatch() {
    { std::lock_guard<std::mutex> lock(mutex_); ended_ = true; }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  DisplayCallWatch(const DisplayCallWatch&) = delete;
  DisplayCallWatch& operator=(const DisplayCallWatch&) = delete;

  // The stream the records belong to. Without one (a worker that only recovers or reads) nothing is written: its
  // caller waits for one answer and knows no other packet.
  void session(std::string id) noexcept { std::lock_guard<std::mutex> lock(mutex_); session_.swap(id); }
  void phase(DisplayPhase value) noexcept { std::lock_guard<std::mutex> lock(mutex_); phase_ = value; }

  class Mark {
   public:
    Mark(DisplayCallWatch& watch, DisplayCall call) noexcept : watch_(watch), slot_(watch.began(call)) {}
    ~Mark() { watch_.cameBack(slot_); }
    Mark(const Mark&) = delete;
    Mark& operator=(const Mark&) = delete;
   private:
    DisplayCallWatch& watch_; size_t slot_;
  };
  template <class Work> auto in(DisplayCall call, Work&& work) { const Mark mark(*this, call); return std::forward<Work>(work)(); }
  // The same functions, each call of theirs marked. An empty one stays empty.
  template <class Result, class... Args> std::function<Result(Args...)> marked(DisplayCall call, std::function<Result(Args...)> work) {
    if (!work) return work;
    return [this, call, work = std::move(work)](Args... args) -> Result { const Mark mark(*this, call); return work(std::forward<Args>(args)...); };
  }

 private:
  // The worker's own thread, a capture thread and the scale's thread may each stand in one.
  static constexpr size_t none_ = 4;
  struct Slot { DisplayCall call = DisplayCall::none; DisplayPhase phase = DisplayPhase::start; uint64_t at = 0; bool told = false; };

  size_t began(DisplayCall call) noexcept {
    try {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!thread_.joinable()) thread_ = std::thread([this] { watch(); });
      for (size_t i = 0; i < slots_.size(); ++i) if (slots_[i].call == DisplayCall::none) {
        slots_[i] = {call, phase_, now_(), false};
        // While anything runs the thread sleeps until the first of them has stood long enough: at most one waking in that
        // time, however many calls come and go.
        if (!waiting_) { waiting_ = true; changed_.notify_all(); }
        return i;
      }
    } catch (...) {}
    return none_;  // no thread to be had, or too many at once: the call runs unmarked
  }
  void cameBack(size_t slot) noexcept {
    if (slot == none_) return;
    uint32_t record = 0; std::string session;
    try {
      std::lock_guard<std::mutex> lock(mutex_);
      const Slot was = std::exchange(slots_[slot], Slot{});
      const uint64_t ms = now_() - was.at;
      if (was.told || ms >= standsMs_) { record = displayCallRecord(was.call, was.phase, true, ms); session = session_; }
    } catch (...) { return; }
    if (record) tell(session, record);
  }
  // One record at a time: the row of a call that stands goes before the row of its coming back.
  void tell(const std::string& session, uint32_t record) noexcept {
    if (session.empty()) return;
    try { std::lock_guard<std::mutex> lock(telling_); write_(session, record); } catch (...) {}
  }
  void watch() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [&] { return ended_ || waiting_; });
      if (ended_) return;
      const uint64_t now = now_();
      uint64_t left = UINT64_MAX;
      std::vector<uint32_t> standing;
      for (auto& slot : slots_) if (slot.call != DisplayCall::none && !slot.told) {
        const uint64_t ms = now - slot.at;
        if (ms >= standsMs_) { standing.push_back(displayCallRecord(slot.call, slot.phase, false, ms)); slot.told = true; }
        else left = std::min(left, standsMs_ - ms);
      }
      if (!standing.empty()) {
        // `telling_` is taken before the lock is given back: a call that comes back now writes after this.
        const std::string session = session_;
        std::unique_lock<std::mutex> telling(telling_);
        lock.unlock();
        for (const auto record : standing) if (!session.empty()) try { write_(session, record); } catch (...) {}
        telling.unlock();
        lock.lock();
        continue;
      }
      if (left == UINT64_MAX) { waiting_ = false; continue; }
      changed_.wait_for(lock, std::chrono::milliseconds(left), [&] { return ended_; });
      if (ended_) return;
    }
  }

  Write write_; uint32_t standsMs_; Now now_;
  std::mutex mutex_, telling_; std::condition_variable changed_;
  std::array<Slot, none_> slots_{}; DisplayPhase phase_ = DisplayPhase::start; std::string session_;
  bool waiting_ = false, ended_ = false;
  std::thread thread_;
};
}  // namespace host
