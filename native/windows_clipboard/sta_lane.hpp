#pragma once
// A thread that takes part in OLE's drag and drop: file-drop-v1 on the Host (what the PC's user dropped is put down there) and
// file-drag-v1 on the PC (what is dragged out of a desktop's picture).
#include <windows.h>
#include <ole2.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace multitap::clipboard {
// One STA thread of its own for a drag or a drop: a program may take as long as it likes inside its Drop, and the clipboard's thread must go on
// serving copies meanwhile. It keeps pumping until the drop is over (end), because a target that copies in the background reads
// through it. Every drop has its own: a read that waits for the PC serves the calls of its thread meanwhile, so on a shared one a read
// of the first drop, answered long ago, could not return before the second one's wait below it was over, and the PC sends the second
// one's files after the first one's. What it runs must not touch its owner after stop() returned false.
class StaLane {
 public:
  StaLane() = default;
  ~StaLane() { end(); (void)stop(); }
  StaLane(const StaLane&) = delete;
  bool post(std::function<void()> work) {
    std::lock_guard lock(state_->mutex);
    if (state_->ended || !state_->wake) return false;
    state_->work.push_back(std::move(work));
    if (!thread_.joinable()) thread_ = std::thread([state = state_] { run(*state); });
    SetEvent(state_->wake); return true;
  }
  // The thread ends once what it runs has returned. Any thread, its own too; it does not wait.
  void end() {
    { std::lock_guard lock(state_->mutex); state_->ended = true; state_->work.clear(); }
    if (state_->wake) SetEvent(state_->wake);
  }
  bool over() { return !thread_.joinable() || WaitForSingleObject(thread_.native_handle(), 0) == WAIT_OBJECT_0; }
  // Ends the thread and waits for it. False: it is inside a program that does not come back, and was left behind.
  bool stop(std::chrono::milliseconds limit = std::chrono::milliseconds(2000)) {
    end();
    if (!thread_.joinable()) return true;
    if (WaitForSingleObject(thread_.native_handle(), DWORD(std::max<long long>(0, limit.count()))) == WAIT_OBJECT_0) { thread_.join(); return true; }
    thread_.detach(); return false;
  }
 private:
  struct State {
    std::mutex mutex; std::deque<std::function<void()>> work; bool ended = false;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~State() { if (wake) CloseHandle(wake); }
  };
  static void run(State& state) {
    const HRESULT com = OleInitialize(nullptr);
    for (;;) {
      std::function<void()> next;
      { std::lock_guard lock(state.mutex); if (state.ended) break; if (!state.work.empty()) { next = std::move(state.work.front()); state.work.pop_front(); } }
      if (next) { try { next(); } catch (...) {} }
      else MsgWaitForMultipleObjectsEx(1, &state.wake, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      MSG message{}; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    if (SUCCEEDED(com)) OleUninitialize();
  }
  std::shared_ptr<State> state_ = std::make_shared<State>(); std::thread thread_;
};
}  // namespace multitap::clipboard
