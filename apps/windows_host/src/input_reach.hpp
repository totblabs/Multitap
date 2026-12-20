#pragma once
// Which windows of the desktop this worker's injected input cannot reach (docs/system-input.md).
//
// Windows drops injected input for a window whose process is above the injecting one, without an error. An
// administrator's worker is at High integrity, so a window of Windows itself on the user's desktop (the question
// before a driver is installed, a program a service shows) takes neither its clicks nor its keys. While such a window
// is in front, or under the place the client points at, the worker asks the service for the SYSTEM injector
// (worker.input.reach); from then on the service routes the stream's input there (system_input.hpp) and marks it,
// and the marks end the asking.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "json_object.hpp"
#include "secure_desktop_scope.hpp"
#include "secure_desktop_worker.hpp"
#include "system_input.hpp"

namespace host::inputreach {

inline constexpr uint64_t askAgainMs = 2000;
inline constexpr auto lookEvery = std::chrono::milliseconds(100);
inline constexpr uint64_t levelKeptMs = 1000;

// When to ask: as soon as a window is out of reach, and again while it stays so and the input still comes unmarked.
class Ask {
 public:
  bool due(bool outOfReach, bool viaSystem, uint64_t nowMs) noexcept {
    if (!outOfReach || viaSystem) { asked_ = false; return false; }
    if (asked_ && nowMs - at_ < askAgainMs) return false;
    asked_ = true; at_ = nowMs;
    return true;
  }

 private:
  bool asked_ = false;
  uint64_t at_ = 0;
};

// The level of a window's process, read again when the window is another one or a second has passed.
// The empty desktop belongs to csrss.exe: no window.
class WindowLevel {
 public:
  uint32_t of(HWND window, uint64_t nowMs) {
    if (!window || window == GetDesktopWindow()) return 0;
    if (window != window_ || nowMs - at_ >= levelKeptMs) { window_ = window; at_ = nowMs; level_ = secure::worker::windowLevel(window); }
    return level_;
  }

 private:
  HWND window_ = nullptr;
  uint64_t at_ = 0;
  uint32_t level_ = 0;
};

inline std::string askJson(const std::string& session, uint32_t worker, uint32_t window) {
  return std::string("{\"type\":\"") + sysinput::controlReach + "\",\"sessionId\":" + jsonQuote(session) + ",\"worker\":" + std::to_string(worker) + ",\"window\":" + std::to_string(window) + '}';
}

// One thread for the time of a stream.
class Watch {
 public:
  Watch() = default;
  ~Watch() { stop(); }
  Watch(const Watch&) = delete;
  Watch& operator=(const Watch&) = delete;

  // aimed: the desktop pixel the client last pointed at. viaSystem: the last input was injected elsewhere.
  // ask: the level of a window this worker cannot reach.
  void start(uint32_t own, std::function<std::optional<POINT>()> aimed, std::function<bool()> viaSystem, std::function<void(uint32_t)> ask) {
    stop();
    if (!secure::inputUnreachable(own, secure::integrityUnknown)) return;  // nothing is above this process
    ending_ = false;
    thread_ = std::thread([this, own, aimed = std::move(aimed), viaSystem = std::move(viaSystem), ask = std::move(ask)] {
      Ask rule; WindowLevel front, below;
      for (;;) {
        { std::unique_lock lock(mutex_); if (wake_.wait_for(lock, lookEvery, [this] { return ending_; })) return; }
        try {
          const uint64_t now = GetTickCount64();
          uint32_t level = front.of(GetForegroundWindow(), now);
          if (!secure::inputUnreachable(own, level)) if (const auto at = aimed()) level = below.of(WindowFromPoint(*at), now);
          if (rule.due(secure::inputUnreachable(own, level), viaSystem(), now)) ask(level);
        } catch (...) {}
      }
    });
  }
  void stop() {
    { std::lock_guard lock(mutex_); ending_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool ending_ = false;
  std::thread thread_;
};

}  // namespace host::inputreach
