#ifndef MULTITAP_SCREEN_RATE_H_
#define MULTITAP_SCREEN_RATE_H_
// The screen's refresh rate, read once a second on a thread of its own: the
// question goes to the desktop window manager, and an answer it holds back must
// not hold a picture thread or the window.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include "render_environment.h"

namespace multitap {
class ScreenRate {
 public:
  static ScreenRate& Instance() { static ScreenRate rate; return rate; }
  // `read` gives the rate (0 unknown); `every` is the time between two readings.
  explicit ScreenRate(std::function<int64_t()> read = [] { return CompositionRefreshHz(); }, std::chrono::milliseconds every = std::chrono::seconds(1))
      : read_(std::move(read)), every_(every) {}
  ~ScreenRate() {
    { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  ScreenRate(const ScreenRate&) = delete;
  ScreenRate& operator=(const ScreenRate&) = delete;
  // The last reading; -1 before the first one. The first call starts the
  // readings, and they rest while nobody asks.
  int64_t Hz() {
    std::call_once(started_, [this] { thread_ = std::thread([this] { Run(); }); });
    if (!asked_.exchange(true)) { { std::lock_guard<std::mutex> lock(mutex_); } wake_.notify_one(); }
    return hz_;
  }

 private:
  void Run() {
    for (;;) {
      asked_ = false;
      hz_ = read_();
      std::unique_lock<std::mutex> lock(mutex_);
      if (wake_.wait_for(lock, every_, [this] { return stop_; })) return;
      wake_.wait(lock, [this] { return stop_ || asked_; });
      if (stop_) return;
    }
  }
  std::function<int64_t()> read_;
  std::chrono::milliseconds every_;
  std::once_flag started_;
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::atomic<bool> asked_{false};
  std::atomic<int64_t> hz_{-1};
};
}  // namespace multitap
#endif
