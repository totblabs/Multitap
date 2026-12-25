#ifndef MULTITAP_PART_CLOCK_H_
#define MULTITAP_PART_CLOCK_H_
// stall-part-v1: where one thread's time goes, part by part, and the processor
// time it used. One thread owns a clock: it enters a part (PartScope), and the
// time until the next change belongs to that part alone, so nested parts never
// count twice. Restart begins a new measurement without leaving the part.
#include <windows.h>
#include <array>
#include <chrono>
#include <cstdint>
#include <utility>

namespace multitap {
class PartClock {
 public:
  using Clock = std::chrono::steady_clock;
  // The numbers go into the stall records (stallPart); never reuse one.
  enum Part : uint8_t { none = 0, waiting = 1, decoding = 2, gpu = 3, tiles = 4, compose = 5, republish = 6, handover = 7, rest = 8, kParts = 9 };
  struct Reading { Part part = none; double part_ms = 0, cpu_ms = 0; };
  // The part entered now; returns the one before it.
  Part Enter(Part part) {
    const auto now = Clock::now();
    spent_[part_] += now - since_; since_ = now;
    return std::exchange(part_, part);
  }
  void Restart() { spent_ = {}; since_ = Clock::now(); cpu_ = ThreadCpu(); }
  // The part most of the time since Restart went to, and how long that was.
  Reading Longest() const {
    Reading reading; Clock::duration most{};
    for (size_t part = 1; part < kParts; ++part) {
      const auto spent = spent_[part] + (part == part_ ? Clock::now() - since_ : Clock::duration{});
      if (spent > most) { most = spent; reading.part = Part(part); }
    }
    reading.part_ms = std::chrono::duration<double, std::milli>(most).count();
    const uint64_t cpu = ThreadCpu();
    reading.cpu_ms = cpu > cpu_ ? double(cpu - cpu_) / 10000.0 : 0;
    return reading;
  }

 private:
  // 100 ns units of the calling thread, kernel and user.
  static uint64_t ThreadCpu() {
    FILETIME created, ended, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user)) return 0;
    return ((uint64_t(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime) + ((uint64_t(user.dwHighDateTime) << 32) | user.dwLowDateTime);
  }
  std::array<Clock::duration, kParts> spent_{};
  Clock::time_point since_ = Clock::now();
  uint64_t cpu_ = 0;
  Part part_ = rest;
};

// A part for as long as this lives; without a clock it does nothing.
class PartScope {
 public:
  PartScope(PartClock* clock, PartClock::Part part) : clock_(clock), before_(clock ? clock->Enter(part) : PartClock::none) {}
  ~PartScope() { if (clock_) clock_->Enter(before_); }
  PartScope(const PartScope&) = delete;
  PartScope& operator=(const PartScope&) = delete;

 private:
  PartClock* clock_;
  PartClock::Part before_;
};
}  // namespace multitap
#endif
