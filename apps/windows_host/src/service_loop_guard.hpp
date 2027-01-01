#pragma once
#include "operational_log.hpp"
#include <array>
#include <atomic>
#include <functional>
#include <optional>

namespace host {
// Steps of the boot service's one-second loop (serviceMain). Fixed numbers:
// they are the `stage` of hostAction 219.
enum class ServiceLoopStep : uint32_t { sessionChange = 1, reload = 2, maintenance = 3, profileRecovery = 4, displayV2Recovery = 5, capabilities = 6, renderObservation = 7, displayAdapters = 8, privateDiagnostic = 9, count = 10 };
// Each loop step runs contained. An exception that escaped one used to end
// serviceMain with SERVICE_STOPPED and an error code, which the installed SCM
// recovery actions do not act on (they cover crashes), so the VM kept no Host
// until someone restarted it. A failed step is skipped for this tick and runs
// again on the next one. Its fixed code is recorded (hostAction 219: stage =
// step, error = consecutive failures, ok = false) on the first failure and then
// at most once per window; the first success after failures records ok = true
// with the failure count. No exception text is recorded.
class ServiceLoopGuard {
 public:
  using Record = std::function<void(uint32_t step, bool ok, uint32_t failures)>;
  explicit ServiceLoopGuard(Record record = {}, uint64_t windowMs = 60000) : record_(std::move(record)), windowMs_(windowMs) {}
  template<class Body> bool run(ServiceLoopStep step, Body&& body, uint64_t nowMs = GetTickCount64()) noexcept {
    const auto index = size_t(step);
    if (!index || index >= states_.size()) return false;
    auto& state = states_[index];
    try { body(); }
    catch (...) {
      state.failures = state.failures < UINT32_MAX ? state.failures + 1 : UINT32_MAX;
      if (state.failures == 1 || nowMs - state.recordedMs >= windowMs_) { state.recordedMs = nowMs; emit(uint32_t(index), false, state.failures); }
      return false;
    }
    if (state.failures) { emit(uint32_t(index), true, state.failures); state = {}; }
    return true;
  }
  uint32_t failures(ServiceLoopStep step) const { const auto index = size_t(step); return index && index < states_.size() ? states_[index].failures : 0; }
 private:
  struct State { uint32_t failures = 0; uint64_t recordedMs = 0; };
  void emit(uint32_t step, bool ok, uint32_t failures) noexcept {
    try {
      if (record_) record_(step, ok, failures);
      else recordHostEvent("hostAction", {{"action", uint32_t(219)}, {"stage", step}, {"ok", ok}, {"error", failures}});
    } catch (...) {}
  }
  Record record_; uint64_t windowMs_; std::array<State, size_t(ServiceLoopStep::count)> states_{};
};
// host-held-v1 (held_record.hpp): the parts of one pass, and the pass's own times. `part` is called when a part
// is done: the time since the mark before it is that part's. Pure: the caller's clock.
enum class ServiceLoopPart : uint32_t { marker = 1, autologon = 2, nativeDisplay = 3, privateDiagnostic = 4, sessionChange = 5, connection = 6, maintenance = 7, profileRecovery = 8, displayV2Recovery = 9, displayAdapters = 10, renderObservation = 11, capabilities = 12, boot = 13 };
class ServiceLoopPass {
 public:
  // A pass this long, or a wait this late, is written. The display publication allows a pass two seconds
  // (native_display_files.hpp); its readers call it old about a second after that.
  static constexpr uint64_t slowMs = 1500, lateMs = 1500;
  struct Slow { uint64_t passMs = 0, partMs = 0; ServiceLoopPart part{}; bool operator==(const Slow&) const = default; };
  // The wait that was asked `askedMs` came back and a pass begins: how late it came, when that is lateMs or
  // more. A wait that a signal ended early is never late, and the first pass has no wait before it.
  std::optional<uint64_t> woke(uint64_t nowMs, uint64_t askedMs) {
    const uint64_t waited = ended_ ? nowMs - endedMs_ : 0;
    startMs_ = markMs_ = nowMs; slowestMs_ = 0; slowest_ = {};
    return ended_ && waited >= askedMs + lateMs ? std::optional<uint64_t>(waited - askedMs) : std::nullopt;
  }
  void part(ServiceLoopPart part, uint64_t nowMs) {
    const uint64_t took = nowMs - markMs_; markMs_ = nowMs;
    if (took > slowestMs_) { slowestMs_ = took; slowest_ = part; }
  }
  // The pass is over: itself and its slowest part, when it took slowMs or more.
  std::optional<Slow> ended(uint64_t nowMs) {
    ended_ = true; endedMs_ = nowMs;
    return nowMs - startMs_ >= slowMs ? std::optional<Slow>(Slow{nowMs - startMs_, slowestMs_, slowest_}) : std::nullopt;
  }
 private:
  uint64_t startMs_ = 0, markMs_ = 0, endedMs_ = 0, slowestMs_ = 0; ServiceLoopPart slowest_{}; bool ended_ = false;
};
// A flag the loop reads on each pass. Setting it also wakes the loop (its
// change event), so a new readiness observation is announced at once instead
// of on the next one-second pass. The event outlives every setter (serviceMain
// closes it after the bridge and its threads are gone).
class LoopWakeFlag {
 public:
  LoopWakeFlag& operator=(bool value) noexcept { value_ = value; if (value) if (const HANDLE event = wake_.load()) SetEvent(event); return *this; }
  bool exchange(bool value) noexcept { return value_.exchange(value); }
  void wake(HANDLE event) noexcept { wake_ = event; }
  // A pass now, with nothing to announce.
  void pass() noexcept { if (const HANDLE event = wake_.load()) SetEvent(event); }
 private:
  std::atomic<bool> value_{false}; std::atomic<HANDLE> wake_{nullptr};
};
}
