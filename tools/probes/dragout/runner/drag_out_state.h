#pragma once
#include <atomic>

// What the keyboard hook (remote_input.cpp) and a drag of files out of the picture (drag_out.h) tell each other: the hook keeps Escape
// from Windows, so OLE never sees the key that ends a drag.
namespace multitap {
inline std::atomic<int> drags_under_way{0};
inline std::atomic<bool> drag_escaped{false};
// desktop-drag-v1: set on a window of this app that takes files (file_drop_target.h). A drag out of another desktop's window goes on over
// it as over any program's; over every other window of the app it does not.
inline constexpr wchar_t takes_files_property[] = L"Multitap.TakesFiles";
}  // namespace multitap
