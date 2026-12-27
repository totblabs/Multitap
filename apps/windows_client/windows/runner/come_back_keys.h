#ifndef MULTITAP_COME_BACK_KEYS_H_
#define MULTITAP_COME_BACK_KEYS_H_
// come-back-keys-v1: a remote window that is in front again has the keyboard
// it had when it was left, without a click. Until a key or a click was meant
// for the desktop, Alt+Tab (Alt+Esc too) is still Windows' own there: it leads
// away from the window as it led to it, so a look at a desktop and back works
// as it does with any other window.
#include <windows.h>
#include <utility>

namespace multitap {

class ReturningKeys {
 public:
  enum class Take {
    kNone,       // an ordinary key of the desktop
    kToWindows,  // Windows gets it, and the desktop does not
    kAltAlone,   // Alt let go of by itself: its press was kept from the desktop
  };
  // [alt]: the Alt that was down as the window came to the front, or 0. It led
  // here, or closed the window before this one: what is pressed with it is
  // Windows' until it is up.
  void Begin(bool came_back, UINT alt = 0) {
    open_ = came_back;
    alt_ = came_back ? alt : 0;
    led_ = alt_ != 0;
  }
  void End() { Begin(false); }
  // It is up already: its release went by before the capture was in.
  void Up(UINT vk) {
    if (vk != alt_) return;
    alt_ = 0;
    led_ = false;
  }
  // Alt is VK_LMENU or VK_RMENU, as the keyboard hook reports it.
  Take Key(UINT vk, bool down) {
    if (!open_) return Take::kNone;
    if (alt_ ? vk == alt_ : down && (vk == VK_LMENU || vk == VK_RMENU)) {
      if (down) { alt_ = vk; return Take::kToWindows; }
      alt_ = 0;
      // It led somewhere, or nowhere else: nothing for the desktop.
      if (std::exchange(led_, false)) return Take::kToWindows;
      open_ = false;
      return Take::kAltAlone;
    }
    if (alt_ && (led_ || vk == VK_TAB || vk == VK_ESCAPE)) {
      led_ = led_ || down;
      return Take::kToWindows;
    }
    if (down) End();
    return Take::kNone;
  }

 private:
  bool open_ = false;  // nothing was meant for the desktop yet
  UINT alt_ = 0;       // the Alt that is down, and went to Windows
  bool led_ = false;   // a key was pressed with it that Windows acts on
};

}  // namespace multitap
#endif  // MULTITAP_COME_BACK_KEYS_H_
