#pragma once
// worker-commands-v1: the service's commands for a stream's worker leave on a thread of their own.
//
// The worker takes its commands one after the other on one thread, and some of them keep it for seconds (a display
// change, a Windows scale). Its pipe holds 64 KiB of waiting commands; past that a write waits until the worker
// reads again. Field, 2026-12-19, after a window was made larger: the service's input thread waited in such a write
// with the pipe's write lock and the session's lifecycle lock, the relay wanted that lock for a new bitrate, and
// for 2.8 s it passed no picture on that the worker had made in time. The service's loop waited 6.2 s for the other.
//
// Now a sender only puts its command down here. The order is the order of send(); one thread writes, and only that
// thread waits for the worker. Everything the service sends a running stream's worker goes this way but the answers to
// the worker's own requests (it reads while it waits for one): a second writer with a shorter patience would leave a
// packet half written in front of the others, and its wait for the pipe would hold whoever joins it.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <windows.h>

namespace host {
class WorkerCommandQueue {
 public:
  struct Hooks {
    // Writes one command whole and may wait for the worker to take it. false: refused (the worker ended, or took
    // nothing for `patience`). It gives up early when `ended` is set.
    std::function<bool(const std::string& line, const std::atomic<bool>& ended)> write;
    // A command waited `ms` before the worker took it, or until it was refused; `waiting` more stood behind it.
    std::function<void(uint64_t ms, size_t waiting)> held;
    // Once, on the first refusal: after it nothing is taken any more. `expired`: the worker lives but takes nothing.
    std::function<void(bool expired)> refused;
  };
  // How long one write waits for the worker. A command that keeps it longer than this has hung it.
  static constexpr std::chrono::milliseconds patience{15000};
  static constexpr uint64_t heldMs = 1500;                    // a wait this long is told
  static constexpr size_t limitBytes = 8u * 1024 * 1024;      // far above what a client sends within `patience`
  static constexpr size_t pacedWaiting = 1;                   // pieces of sendPaced that stand behind the one being written

  // `waits`: the write's own patience, when it is not the product's (tests).
  explicit WorkerCommandQueue(Hooks hooks, std::chrono::milliseconds waits = patience) : hooks_(std::move(hooks)), waits_(waits), thread_([this] { run(); }) {}
  ~WorkerCommandQueue() { close(); }
  WorkerCommandQueue(const WorkerCommandQueue&) = delete;
  WorkerCommandQueue& operator=(const WorkerCommandQueue&) = delete;

  // Any thread; never waits for the worker. false: this command will not reach it.
  bool send(std::string line) { return put(std::move(line), false); }
  // For a sender with more to bring than the worker may take at once (the clipboard's pieces of a file): it waits here
  // until the worker has taken its earlier ones, so its own source waits too. `hurry`: the session ends, so the piece is
  // put down without waiting (it is asked again every `hurryMs`).
  bool sendPaced(std::string line, const std::function<bool()>& hurry) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      while (!ended_ && !refused_ && paced_ >= pacedWaiting && !(hurry && hurry())) changed_.wait_for(lock, hurryMs);
    }
    return put(std::move(line), true);
  }
  // Ends the write that waits, drops what is left and joins. Not from a hook.
  void close() {
    { std::lock_guard<std::mutex> lock(mutex_); ended_ = true; clear(); }
    std::lock_guard<std::mutex> join(join_);
    if (thread_.joinable()) thread_.join();
  }
  size_t waiting() { std::lock_guard<std::mutex> lock(mutex_); return queue_.size(); }

 private:
  static constexpr std::chrono::milliseconds hurryMs{50};
  struct Entry { std::string line; bool paced; };
  bool put(std::string line, bool paced) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (ended_ || refused_) return false;
      if (bytes_ + line.size() <= limitBytes) {
        bytes_ += line.size();
        queue_.push_back({std::move(line), paced});
        if (paced) ++paced_;
        changed_.notify_all();
        return true;
      }
    }
    refuse(true);
    return false;
  }
  void clear() { queue_.clear(); bytes_ = 0; paced_ = 0; changed_.notify_all(); }  // under mutex_
  void refuse(bool expired) {
    { std::lock_guard<std::mutex> lock(mutex_); if (std::exchange(refused_, true)) return; clear(); }
    if (hooks_.refused) try { hooks_.refused(expired); } catch (...) {}
  }
  void run() {
    // Input goes this way: not behind an encoder that uses every core.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    for (;;) {
      std::string line;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return ended_ || refused_ || !queue_.empty(); });
        if (ended_ || refused_) return;
        line = std::move(queue_.front().line);
        bytes_ -= line.size();
        if (queue_.front().paced) { --paced_; changed_.notify_all(); }
        queue_.pop_front();
      }
      const auto began = std::chrono::steady_clock::now();
      bool written = false;
      try { written = hooks_.write(line, ended_); } catch (...) {}
      if (ended_) return;
      const auto took = std::chrono::steady_clock::now() - began;
      const auto ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
      if (ms >= heldMs && hooks_.held) try { hooks_.held(ms, waiting()); } catch (...) {}
      if (!written) { refuse(took >= waits_); return; }
    }
  }
  Hooks hooks_;
  const std::chrono::milliseconds waits_;
  std::mutex mutex_, join_;
  std::condition_variable changed_;
  std::deque<Entry> queue_;
  size_t bytes_ = 0, paced_ = 0;
  bool refused_ = false;
  std::atomic<bool> ended_{false};
  std::thread thread_;  // last: it uses everything above
};

// What kept the worker's command loop: one command that took slowCommandMs or more while a stream runs (hostAction 200
// stage 256, error = code << 24 | milliseconds). 0: a command that may take long and has its own times (a start, a
// resize, a stop, the service's private requests). A new number goes at the end: the records carry them.
inline constexpr uint32_t slowCommandMs = 500;
inline uint32_t slowCommandCode(std::string_view type) noexcept {
  if (type == "input") return 1;
  if (type == "input.reset") return 2;
  if (type == "clip.packet") return 3;
  if (type == "display.scale") return 4;
  if (type == "stream.lossless") return 5;
  if (type == "stream.bitrate" || type == "stream.tracks.bitrate") return 6;
  if (type == "stream.keyframe" || type == "stream.recover" || type == "worker.tracks.repair") return 7;
  if (type == "caret.watch") return 8;
  if (type.substr(0, 7) == "cursor.") return 9;
  if (type.substr(0, 8) == "session." || type.substr(0, 7) == "worker." || type == "stream.resize" || type == "stream.tracks.resize") return 0;
  return 10;
}
inline uint32_t slowCommandRecord(uint32_t code, uint64_t ms) noexcept { return code << 24 | uint32_t(ms > 0xffffffu ? 0xffffffu : ms); }

// scale-beside-v1: work the worker's command loop must not wait for (a Windows scale: the call returns when the
// desktop's programs have taken the new scale, which took seconds on a busy machine). One piece after the other, in
// the order of run(), on a thread of its own. settle(): the loop waits for it all before anything that must not
// meet it (a display change, the session's end).
class BesideLoop {
 public:
  using Slow = std::function<void(uint32_t ms)>;
  static constexpr uint32_t slowMs = 500;
  explicit BesideLoop(Slow slow = {}) : slow_(std::move(slow)) {}
  ~BesideLoop() {
    { std::lock_guard<std::mutex> lock(mutex_); ended_ = true; changed_.notify_all(); }
    if (thread_.joinable()) thread_.join();
  }
  BesideLoop(const BesideLoop&) = delete;
  BesideLoop& operator=(const BesideLoop&) = delete;

  void run(std::function<void()> work) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!thread_.joinable()) try { thread_ = std::thread([this] { loop(); }); } catch (...) {}
      if (thread_.joinable()) { work_.push_back(std::move(work)); changed_.notify_all(); return; }
    }
    one(work);  // no thread to be had: as it was, on the loop
  }
  void settle() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return work_.empty() && !busy_; });
  }

 private:
  void one(const std::function<void()>& work) {
    const auto began = std::chrono::steady_clock::now();
    try { work(); } catch (...) {}
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    if (ms >= int64_t(slowMs) && slow_) try { slow_(uint32_t(ms > INT32_MAX ? INT32_MAX : ms)); } catch (...) {}
  }
  void loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [&] { return ended_ || !work_.empty(); });
      if (work_.empty()) return;
      const auto work = std::move(work_.front());
      work_.pop_front();
      busy_ = true;
      lock.unlock();
      one(work);
      lock.lock();
      busy_ = false;
      changed_.notify_all();
    }
  }
  Slow slow_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<std::function<void()>> work_;
  bool busy_ = false, ended_ = false;
  std::thread thread_;
};
}
