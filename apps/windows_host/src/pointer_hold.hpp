#pragma once
// pointer-hold-v1, the service's part (held_input.hpp): one per stream. It asks for the Host's own USB mouse
// (pointer_device.hpp) and for the SYSTEM injector when the client first holds the mouse, tells the injector whether
// that mouse takes reports, and carries out what the injector sends back: reports to the mouse, how the pointer stands to
// the client. Whatever ends (the hold, the injector, the stream, the client's connection), no button stays down.
//
// Everything of Windows but the pipe is handed in (Env), so the tests run it with a pipe of their own.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "held_input.hpp"

namespace host::held {

// hostAction 200 stage 246 (system_input.hpp), kinds of a stream that held the pointer; counts only.
//  26 reports sent to the USB mouse     27 places the client named      28 reports that corrected an earlier one
//  29 buttons that did not wait for a late report  30 the longest a button waited (microseconds)
//  31 reports given up                  32 changes between places and movement
//  33 times the client held the mouse; value = count | (1 << 20 when the USB mouse was there at the end of a hold)
//  34 the longest a report took until Windows had it (microseconds)
//  35 the longest the pointer lagged behind that, held up by programs that watch the mouse (microseconds)
//  36 reports whose coming Windows' history of the pointer told of
//  37 one window that was in front meanwhile (held::Stay); value = how long, in tenths of a second | (1 << 20 when it filled the
//     screen). One row for each window, for at most four of an injector and eight of a stream. The row's other numbers (WindowRow):
//       expected  reports with movement                    items   movements in Windows' history
//       width     how far the mouse went, in counts        height  how far the pointer went, in pixels
//       missing   the pointer stood still although the hand moved   missingOwned  the program had a pointer of its own
//       dropped   the cursor was hidden                    kib     it was kept on a spot   (these four in tenths of a second)
//       fallback  inputs without the USB mouse             cause   times something else moved the pointer
//       format    Windows' pointer speed (1..20) | (1 << 5 with pointer precision) | what the pointer of its own was known by << 6
//                 (Stay::why: 1 taken from its places, 2 put back on a spot again, 4 it did not follow the hand)
//       stale     how long before the end the client last held the mouse there, in tenths of a second
inline constexpr uint32_t record246HeldReports = 26, record246HeldPlaces = 27, record246HeldSecond = 28, record246HeldMissed = 29,
    record246HeldSlowest = 30, record246HeldSilent = 31, record246HeldSwitches = 32, record246Holds = 33, record246HeldLate = 34, record246HeldLag = 35, record246HeldTold = 36, record246HeldWindow = 37;
struct WindowRow {
  uint32_t value = 0, expected = 0, items = 0, width = 0, height = 0, missing = 0, missingOwned = 0, dropped = 0, kib = 0, fallback = 0, cause = 0, format = 0, stale = 0;
  friend bool operator==(const WindowRow&, const WindowRow&) = default;
};
inline WindowRow windowRow(const Stay& stay) {
  const auto of = [&stay](Stay::Of which) { return uint32_t(std::clamp(stay.of[which], 0.0, double(recordMost))); };
  return {std::min<uint32_t>(of(Stay::front), 0xfffff) | (stay.full ? 1u << 20 : 0), of(Stay::sent), of(Stay::told), of(Stay::counts), of(Stay::pixels), of(Stay::stood), of(Stay::own), of(Stay::hidden), of(Stay::bound),
          of(Stay::injected), of(Stay::strays), uint32_t(stay.speed | stay.why << 6), of(Stay::ago)};
}

class PointerHold {
 public:
  // Called from the client's side, from this object's thread and from the relay's; none of them may call back in here.
  struct Env {
    std::function<void()> ask;                                           // plug the USB mouse in; returns at once
    std::function<bool()> ready;                                         // Windows reads that mouse
    std::function<void(const std::array<uint8_t, 7>&, bool whole, bool alone)> report;  // one report of it (held::Report)
    std::function<void()> release;                                       // its buttons go up
    std::function<void()> start;                                         // this stream needs its injector; returns at once
    std::function<void(const std::string&)> injector;                    // a message for the injector, also for a later one
    std::function<void(const Standing&)> tell;                           // to the client
    std::function<void(uint32_t kind, uint32_t value)> record;           // counts, at the end
    std::function<void(const WindowRow&)> window;                        // one window that was in front, then too
  };
  static constexpr DWORD lookMs = 50;      // how often the USB mouse is looked at while the client holds
  static constexpr uint32_t startLimit = 8;  // injectors asked for by one stream
  static constexpr size_t staysMost = 8;     // windows recorded for one stream

  explicit PointerHold(Env env) : env_(std::move(env)) {}
  ~PointerHold() { close(); if (stop_) CloseHandle(stop_); }
  PointerHold(const PointerHold&) = delete;
  PointerHold& operator=(const PointerHold&) = delete;

  // The client's word. Every `on` is answered with how the pointer stands, also the same again: the injector does that, and
  // where there is none, without().
  void want(bool on) {
    std::lock_guard lock(mutex_);
    if (closed_) return;
    if (on && !on_) ++holds_;
    on_ = on;
    if (on) env_.ask();
    // Also at the end: a button that is down comes up by its own release as long as the USB mouse is there.
    device_ = env_.ready();
    env_.injector(holdJson({on_, device_}));
    if (on && !reading_) start();
  }
  // The client, or the Host's own channel, is away: nobody holds the mouse. It is asked for again after that.
  void away() { std::lock_guard lock(mutex_); if (!on_ || closed_) return; on_ = device_ = false; env_.injector(holdJson({false, false})); }
  bool on() const { std::lock_guard lock(mutex_); return on_; }
  // An injector's records are being read.
  bool served() const { std::lock_guard lock(mutex_); return reading_; }
  // The relay's thread: the injector this stream needs could not be started.
  void failed() { std::lock_guard lock(mutex_); if (on_ && !closed_ && !reading_) without(); }

  // The relay's thread: the pipe of a new injector.
  void attach(HANDLE reports) {
    if (thread_.joinable()) thread_.join();  // the one before it has ended: its pipe is broken
    std::lock_guard lock(mutex_);
    if (closed_ || !reports) { if (reports) CloseHandle(reports); return; }
    reading_ = true;
    try { thread_ = std::thread([this, reports] { serve(reports); }); }
    catch (...) { reading_ = false; CloseHandle(reports); }
  }
  // The relay's end, once its injector has ended (so its last records are in the pipe).
  void close() {
    { std::lock_guard lock(mutex_); closed_ = true; on_ = false; }
    SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (std::exchange(recorded_, true) || !holds_) return;
    env_.record(record246Holds, std::min<uint32_t>(holds_, 0xfffff) | (hadDevice_ ? 1u << 20 : 0));
    const std::pair<uint32_t, uint32_t> all[] = {{record246HeldReports, counts_.reports}, {record246HeldPlaces, counts_.places}, {record246HeldSecond, counts_.second},
        {record246HeldMissed, counts_.missed}, {record246HeldSlowest, counts_.slowestUs}, {record246HeldSilent, counts_.silent}, {record246HeldSwitches, counts_.switches},
        {record246HeldLate, counts_.lateUs}, {record246HeldLag, counts_.lagUs}, {record246HeldTold, counts_.told}};
    for (const auto& [kind, value] : all) if (value) env_.record(kind, value);
    if (env_.window) for (const Stay& stay : stays_) env_.window(windowRow(stay));
  }

 private:
  void start() { if (starts_ < startLimit) { ++starts_; env_.start(); } else without(); }
  // Nobody carries the pointer to a place: the client goes on with movement, as relative-mouse-v1 does, and that is injected.
  void without() { Standing standing; standing.movement = true; env_.tell(standing); }
  void serve(HANDLE pipe) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);  // a report waits for nothing here
    const HANDLE read = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::array<uint8_t, recordBytes * 32> bytes{};
    size_t held = 0;
    bool pending = false;
    OVERLAPPED operation{};
    operation.hEvent = read;
    while (read) {
      DWORD got = 0;
      if (!pending) {
        ResetEvent(read);
        if (!ReadFile(pipe, bytes.data() + held, DWORD(bytes.size() - held), nullptr, &operation) && GetLastError() != ERROR_IO_PENDING) break;
        pending = true;
      }
      const HANDLE events[] = {read, stop_};
      const DWORD woke = WaitForMultipleObjects(2, events, FALSE, lookMs);
      if (woke == WAIT_TIMEOUT) { look(); continue; }
      if (woke != WAIT_OBJECT_0) break;
      pending = false;
      if (!GetOverlappedResult(pipe, &operation, &got, FALSE) || !got) break;
      held += got;
      size_t at = 0;
      bool sound = true;
      for (; held - at >= recordBytes; at += recordBytes) if (const auto record = unpacked(bytes.data() + at)) take(*record); else { sound = false; break; }
      if (!sound) break;
      if (at) { std::copy(bytes.begin() + at, bytes.begin() + held, bytes.begin()); held -= at; }
      if (GetTickCount64() - lookedAt_ >= lookMs) look();
    }
    if (pending) { DWORD got = 0; CancelIoEx(pipe, &operation); (void)GetOverlappedResult(pipe, &operation, &got, TRUE); }
    if (read) CloseHandle(read);
    CloseHandle(pipe);
    // Whatever its injector held is let go of. The client still holds the mouse: another injector, if this stream may have one.
    env_.release();
    std::lock_guard lock(mutex_);
    reading_ = false;
    if (on_ && !closed_) start();
  }
  void take(const Record& record) {
    if (record.kind == Record::Kind::report) { env_.report(record.report, record.whole, record.alone); return; }
    if (record.kind == Record::Kind::standing) { env_.tell(record.standing); return; }
    if (record.kind == Record::Kind::stay) { if (stays_.size() < staysMost) stays_.push_back(record.stay); return; }
    // Counts of the injector so far (one per injector: they add up).
    counts_.reports += record.counts.reports; counts_.places += record.counts.places; counts_.second += record.counts.second; counts_.missed += record.counts.missed;
    counts_.slowestUs = std::max(counts_.slowestUs, record.counts.slowestUs); counts_.silent += record.counts.silent; counts_.switches += record.counts.switches;
    counts_.lateUs = std::max(counts_.lateUs, record.counts.lateUs); counts_.lagUs = std::max(counts_.lagUs, record.counts.lagUs); counts_.told += record.counts.told;
  }
  // The USB mouse came or went. That it went is told after the hold too: a button of it may still be down.
  void look() {
    lookedAt_ = GetTickCount64();
    std::lock_guard lock(mutex_);
    if (closed_) return;
    const bool ready = env_.ready();
    if (on_ && ready) hadDevice_ = true;
    if (ready == device_ || (ready && !on_)) return;
    device_ = ready;
    if (on_ && !ready) env_.ask();
    env_.injector(holdJson({on_, ready}));
  }

  Env env_;
  mutable std::mutex mutex_;
  std::thread thread_;
  const HANDLE stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  bool on_ = false, device_ = false, reading_ = false, closed_ = false, recorded_ = false, hadDevice_ = false;
  uint32_t holds_ = 0, starts_ = 0;
  uint64_t lookedAt_ = 0;   // the reader's thread
  Counts counts_;           // the reader's thread, then close()
  std::vector<Stay> stays_; // the same
};

}  // namespace host::held
