#pragma once
// capture-hold-v1: Windows' own capture service stays up for as long as a stream's worker lives.
//
// Windows Graphics Capture answers through a per-user service (CaptureService_<id>) that starts when a program asks for
// a monitor's capture item and stops the moment the last item is let go; the question whether capture is supported
// starts and stops it once more. A start of that service costs 40 ms on an idle PC, and now and then Windows lets
// everyone who asks wait 2.05 s for it (three programs asking in turn, 2026-12-19: all three waited 1957 to 2053 ms at
// the same moment). Field 12-17 to 12-19: 3 of 40 streams spent 2074 to 2102 ms in making the item, which is the whole
// of the slowest starts, and every resize built a new capture and started the service again.
//
// An item by itself captures nothing, shows no border and takes no picture. One is asked for while the display is still
// being prepared, so the service's start runs beside that work, and it is kept until the worker ends, so no later
// capture of that stream starts the service. Asking happens on a thread of its own: an answer that takes its time, or
// never comes, holds up nothing, and the capture then asks as it did before.
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace host {
class CaptureServiceHold {
 public:
  using Token = std::shared_ptr<void>;  // letting go of it lets go of the item
  using Ask = std::function<Token()>;
  CaptureServiceHold() : state_(std::make_shared<State>()) {}
  ~CaptureServiceHold() { end(); }
  CaptureServiceHold(const CaptureServiceHold&) = delete;
  CaptureServiceHold& operator=(const CaptureServiceHold&) = delete;
  // Once at a time: nothing while an earlier one is asked for or held.
  void begin(Ask ask) noexcept {
    try {
      {
        std::lock_guard lock(state_->mutex);
        if (!ask || state_->asking || state_->held || state_->ended) return;
        state_->asking = true;
      }
      try {
        std::thread([state = state_, ask = std::move(ask)] {
          Token token;
          try { token = ask(); } catch (...) { token.reset(); }
          // After end() the item is let go right here, outside the lock.
          std::lock_guard lock(state->mutex);
          state->asking = false;
          if (!state->ended) state->held = std::exchange(token, {});
        }).detach();
      } catch (...) { std::lock_guard lock(state_->mutex); state_->asking = false; }
    } catch (...) { }
  }
  // Never waits for an answer that is still out.
  void end() noexcept {
    Token token;
    { std::lock_guard lock(state_->mutex); state_->ended = true; token = std::exchange(state_->held, {}); }
  }
  bool holding() const { std::lock_guard lock(state_->mutex); return bool(state_->held); }
  // 0 nothing is held (never asked, or Windows refused), 1 still being asked for, 2 held.
  uint32_t standing() const { std::lock_guard lock(state_->mutex); return state_->held ? 2 : state_->asking ? 1 : 0; }
 private:
  struct State { std::mutex mutex; bool asking = false, ended = false; Token held; };
  std::shared_ptr<State> state_;
};
}
