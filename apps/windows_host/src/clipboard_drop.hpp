#pragma once
// file-drop-v1 on the Host: the thread drops run on, and what lies under a point of this desktop.
#include "file_drop.hpp"
#include "pull.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace host {
// What a drop at a point would meet: its top-level window, and whether that is Explorer's (a folder, the desktop, the taskbar).
// Explorer copies virtual files in the background, so it is given nothing else; another program may need real files.
struct ClipboardDropTarget { HWND window = nullptr; bool explorer = false; };
inline ClipboardDropTarget clipboardDropTargetAt(POINT at) {
  ClipboardDropTarget target; const HWND under = WindowFromPoint(at);
  if (!under) return target;
  target.window = GetAncestor(under, GA_ROOT);
  DWORD process = 0; GetWindowThreadProcessId(target.window, &process);
  const HANDLE opened = process ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process) : nullptr;
  if (!opened) return target;
  wchar_t path[MAX_PATH * 2]{}; DWORD size = DWORD(std::size(path));
  if (QueryFullProcessImageNameW(opened, 0, path, &size)) {
    const std::wstring name(path, size); const auto slash = name.rfind(L'\\');
    target.explorer = _wcsicmp(name.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), L"explorer.exe") == 0;
  }
  CloseHandle(opened);
  return target;
}

// One STA thread of its own for a drop: a program may take as long as it likes inside its Drop, and the clipboard's thread must go on
// serving copies meanwhile. It keeps pumping until the drop is over (end), because a target that copies in the background reads
// through it. Every drop has its own: a read that waits for the PC serves the calls of its thread meanwhile, so on a shared one a read
// of the first drop, answered long ago, could not return before the second one's wait below it was over, and the PC sends the second
// one's files after the first one's. What it runs must not touch its owner after stop() returned false.
class ClipboardDropLane {
 public:
  ClipboardDropLane() = default;
  ~ClipboardDropLane() { end(); (void)stop(); }
  ClipboardDropLane(const ClipboardDropLane&) = delete;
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

// One drop from its request until its files are read (or it failed). `off`: nobody wants it any more.
struct ClipboardDrop {
  std::string id; std::atomic<bool> off{false};
  std::shared_ptr<multitap::clipboard::PullOffer> offer;  // the worker's pullMutex_
  const std::shared_ptr<ClipboardDropLane> lane = std::make_shared<ClipboardDropLane>();
};
}  // namespace host
