#ifndef MULTITAP_DESKTOP_SWITCH_H_
#define MULTITAP_DESKTOP_SWITCH_H_
// desktop-switch-v1: Ctrl+Alt+Shift+Tab goes to the next desktop's window.
#include <windows.h>
#include <array>
#include <utility>

namespace multitap {

// Posted to the session window the keys were pressed in.
constexpr UINT kNextDesktopMessage = WM_APP + 197;

// The one after [from] of [count] windows in their order, round to the first;
// [from] itself when no other can be shown.
template <typename Usable>
size_t NextWindow(size_t count, size_t from, const Usable& usable) {
  for (size_t step = 1; step < count; ++step)
    if (const size_t at = (from + step) % count; usable(at)) return at;
  return from;
}

using KeysDown = std::array<bool, 256>;

inline bool IsSwitchModifier(UINT vk) {
  return vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LSHIFT || vk == VK_RSHIFT;
}
// Ctrl, Alt and Shift are all down, whichever side.
inline bool SwitchModifiersDown(const KeysDown& down) {
  return (down[VK_LCONTROL] || down[VK_RCONTROL]) && (down[VK_LMENU] || down[VK_RMENU]) &&
      (down[VK_LSHIFT] || down[VK_RSHIFT]);
}

// The keys of the shortcut between two windows. The hook kept their presses
// from Windows, so nobody else knows that they are down: the next window's
// capture asks here, a second Tab meanwhile goes on to the window after it,
// and a release here goes nowhere, as its press did.
class CarriedKeys {
 public:
  // Held for longer without a key event, a release may have been missed (the
  // lock screen, a Windows security window): then nothing is assumed.
  static constexpr DWORD kLongest = 3000;
  enum class Take { kPass, kKeep, kSwitch };

  void Begin(const KeysDown& down, HWND window, DWORD now) {
    down_ = down;
    window_ = window;
    time_ = now;
    any_ = true;
  }
  void End() { any_ = false; down_.fill(false); window_ = nullptr; }
  bool active(DWORD now) const { return any_ && now - time_ < kLongest; }
  bool any() const { return any_; }
  HWND window() const { return window_; }
  // Down now without Windows knowing; none when that is not certain.
  KeysDown TakeDown(DWORD now) {
    const KeysDown down = active(now) ? down_ : KeysDown{};
    End();
    return down;
  }

  // [windows]: what Windows itself has down, for keys pressed before capture.
  Take Key(UINT vk, bool down, const KeysDown& windows, DWORD now) {
    if (!active(now)) { End(); return Take::kPass; }
    if (vk >= down_.size()) return Take::kPass;
    if (!down) {
      if (!down_[vk]) return Take::kPass;
      time_ = now;
      down_[vk] = false;
      bool left = false;
      for (const bool one : down_) left = left || one;
      if (!left) End();
      return Take::kKeep;
    }
    if (down_[vk]) { time_ = now; return Take::kKeep; }  // a repeat
    KeysDown all = windows;
    for (size_t i = 0; i < all.size(); ++i) all[i] = all[i] || down_[i];
    if (vk != VK_TAB || !SwitchModifiersDown(all)) return Take::kPass;
    time_ = now;
    down_[vk] = true;
    return Take::kSwitch;
  }

 private:
  KeysDown down_{};
  HWND window_ = nullptr;
  DWORD time_ = 0;
  bool any_ = false;
};

}  // namespace multitap
#endif  // MULTITAP_DESKTOP_SWITCH_H_
