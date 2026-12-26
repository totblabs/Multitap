#pragma once
// file-drop-v1 on the Host: the thread drops run on, and what lies under a point of this desktop.
#include "file_drop.hpp"
#include "pull.hpp"
#include "sta_lane.hpp"
#include <atomic>
#include <functional>
#include <memory>
#include <string>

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

// The thread a drop runs on (sta_lane.hpp says why it is one of its own).
using ClipboardDropLane = multitap::clipboard::StaLane;

// One drop from its request until its files are read (or it failed). `off`: nobody wants it any more.
struct ClipboardDrop {
  std::string id; std::atomic<bool> off{false};
  std::shared_ptr<multitap::clipboard::PullOffer> offer;  // the worker's pullMutex_
  const std::shared_ptr<ClipboardDropLane> lane = std::make_shared<ClipboardDropLane>();
};
}  // namespace host
