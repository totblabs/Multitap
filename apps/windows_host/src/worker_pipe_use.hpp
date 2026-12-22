#pragma once
// pipe-withdrawn-v1: the handle of a stream's worker pipe, for the service's threads that do not own it.
//
// The pipe belongs to the stream's thread (UserWorker closes it when that thread's scope ends). The channel's thread,
// the tracks' thread and the clipboard's thread write commands into it and cancel its I/O. They used to read the
// handle from an atomic and then use it, and the stream's thread cleared that atomic only at its normal end. A start
// that failed with an exception closed the handle first and cleared the atomic seconds later (after the wait for the
// worker's exit, up to 13 s, and the stop of every channel): a command or a cancel of that time went to a closed
// handle, or to whatever Windows had given the same number since.
//
// Here the handle leaves only inside use(): the owner withdraws it before it closes it, on every way out of its
// scope, and the withdrawal waits until every use that took the handle has ended. A use that waits in a write on
// the pipe is ended by the withdrawal's cancel, so the owner does not wait out that write's patience.
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <utility>
#include <windows.h>

namespace host {
class WorkerPipeUse {
 public:
  WorkerPipeUse() = default;
  WorkerPipeUse(const WorkerPipeUse&) = delete;
  WorkerPipeUse& operator=(const WorkerPipeUse&) = delete;

  // The owner's hold on what it published. Declare it right after the pipe's owner, so that it goes first.
  class Published {
   public:
    Published(WorkerPipeUse& use, HANDLE pipe) : use_(use) { use_.pipe_.store(pipe); }
    ~Published() { withdraw(); }
    Published(const Published&) = delete;
    Published& operator=(const Published&) = delete;
    // After this returns no other thread has the handle or can get it. More than once is allowed.
    void withdraw() noexcept {
      const auto pipe = use_.pipe_.exchange(nullptr);  // from here on a use finds no pipe
      if (!pipe) return;
      // A use that took the handle before holds the lock until it has ended. One that waits in the pipe returns at
      // the cancel; one that had the handle but had not begun its write yet returns at the next cancel. A use that
      // arrives from here on does not come to the lock at all, so it is neither held nor in the way.
      while (!use_.lock_.try_lock()) { CancelIoEx(pipe, nullptr); Sleep(1); }
      use_.lock_.unlock();
    }

   private:
    WorkerPipeUse& use_;
  };

  // Any thread but the owner's, and never from inside another use() (the lock is not recursive). false: there is no
  // pipe now, `work` was not called. `work` must not wait for the owner's thread.
  template <class Work>
  bool use(Work&& work) {
    if (!pipe_.load()) return false;  // without the lock: see withdraw()
    std::shared_lock<std::shared_mutex> held(lock_);
    const auto pipe = pipe_.load();
    if (!pipe) return false;
    std::forward<Work>(work)(pipe);
    return true;
  }
  // Only whether a pipe is published at this moment: an early way out for a caller, never a reason to use a handle.
  bool open() const noexcept { return pipe_.load() != nullptr; }

 private:
  std::atomic<HANDLE> pipe_{nullptr};
  std::shared_mutex lock_;
};
}
