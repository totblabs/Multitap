#pragma once
#include "support.hpp"
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace host {
// welcome-wait-v1. After Windows starts, the session counts as signed in and unlocked while its welcome screen still
// shows. A worker started in that moment finds no desktop it may look at (interactiveDesktopAvailable), and the service
// looked again five seconds later (DisplayReadinessCache::notReadyMaxAge). So a desktop that had been turned on was ready
// 7.6 seconds after its Host started (the middle of 41 starts of Windows, never under 5.7), and after half a second when only
// the Host started again (the middle of 140). Until a worker has found the desktop after a sign-in, an unlock or the service's start, the worker therefore watches
// for it before it is told to look or to switch the outputs on. The service asks on its own (worker.desktop.await), before
// any other command: a wait that is ended from outside has changed nothing, so it is no activation that was cut off.
inline constexpr uint32_t workerDesktopWaitMs = 5000, workerDesktopStepMs = 25;
struct DesktopWait { bool available = false; uint32_t waitedMs = 0; };
// The worker's side. `alive`: the service still holds its end of the pipe. `nowMs`: a real clock, for a nap takes as long as
// Windows' timer makes it (25 ms are 31 as a rule, and more while Windows starts).
template<class Available, class Alive, class Nap, class Now> DesktopWait awaitDesktop(Available&& available, Alive&& alive, Nap&& nap, Now&& nowMs, uint32_t limitMs = workerDesktopWaitMs) {
  DesktopWait result; const uint64_t began = nowMs();
  for (;;) {
    if (available()) { result.available = true; return result; }
    if (result.waitedMs >= limitMs || !alive()) return result;
    nap(workerDesktopStepMs); result.waitedMs = uint32_t(nowMs() - began);
  }
}
inline std::string desktopWaitRequest() { return "{\"type\":\"worker.desktop.await\",\"limitMs\":" + std::to_string(workerDesktopWaitMs) + '}'; }
// The limit of a request, nullopt for anything else.
inline std::optional<uint32_t> desktopWaitLimit(const Json& command) {
  if (command.get("type").string() != "worker.desktop.await") return std::nullopt;
  const double limit = command.get("limitMs").number(-1);
  if (limit < 1 || limit > workerDesktopWaitMs || limit != double(uint32_t(limit))) return std::nullopt;
  return uint32_t(limit);
}
inline std::string desktopWaitReply(const DesktopWait& wait) {
  return std::string("{\"type\":\"worker.desktop\",\"available\":") + (wait.available ? "true" : "false") + ",\"waitedMs\":" + std::to_string(wait.waitedMs) + '}';
}
inline std::optional<DesktopWait> parseDesktopWait(const std::string& text) {
  try {
    const auto value = JsonParser::parse(text);
    if (value.get("type").string() != "worker.desktop" || !std::holds_alternative<bool>(value.get("available").value)) return std::nullopt;
    const double waited = value.get("waitedMs").number(-1);
    if (waited < 0 || waited > 60000 || waited != double(uint32_t(waited))) return std::nullopt;
    return DesktopWait{value.get("available").boolean(), uint32_t(waited)};
  } catch (...) { return std::nullopt; }
}
}
