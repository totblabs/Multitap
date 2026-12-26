#pragma once
#include <atomic>

// What the keyboard hook (remote_input.cpp) and a drag of files out of the picture (drag_out.h) tell each other: the hook keeps Escape
// from Windows, so OLE never sees the key that ends a drag.
namespace multitap {
inline std::atomic<int> drags_under_way{0};
inline std::atomic<bool> drag_escaped{false};
}  // namespace multitap
