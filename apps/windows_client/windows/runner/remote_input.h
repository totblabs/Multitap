#ifndef MULTITAP_REMOTE_INPUT_H_
#define MULTITAP_REMOTE_INPUT_H_
#include <windows.h>
#include <flutter/encodable_value.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include "come_back_keys.h"
#include "desktop_switch.h"
#include "relative_mouse.h"
namespace multitap {
// The keyboard of a session window while the remote view owns input focus.
//
// The keyboard hook runs on a thread of its own. Windows waits about 300 ms for
// a hook and then gives the key to the window in front instead (measured,
// 2026-12-21), so a hook on the window thread loses keys whenever that thread
// is busy, and holds up the keyboard of the whole PC meanwhile. Here a key is
// taken at once, and waits in order until the window thread tells the remote.
//
// Everything public runs on the window thread, and the callback too.
class RemoteInput {
 public:
  using Callback = std::function<void(flutter::EncodableMap)>;
  explicit RemoteInput(Callback callback) : callback_(std::move(callback)) {}
  ~RemoteInput();
  RemoteInput(const RemoteInput&) = delete;
  RemoteInput& operator=(const RemoteInput&) = delete;
  // [came_back]: the window is in front again and had the keyboard when it
  // was left (come-back-keys-v1).
  bool Capture(HWND window, bool enabled, bool came_back = false);
  // The window is no longer in front: the capture ends, and its end says so.
  void Leave();
  // The picture was clicked: what [came_back] keeps for Windows is over.
  void Used();
  // Keyboard capture is active (the remote view owns input focus).
  bool captured() const { return captured_; }
  // The current captured session negotiated committed Unicode text. A new
  // policy cannot complete a partial packet left by the previous policy.
  void SetTextInputEnabled(bool enabled);
  // While the focused session grants mouse lock, Ctrl+Alt+Shift+Z toggles its
  // option locally, including from off. Retire messages queued by an earlier
  // capture or a previous arm/disarm cycle before the root dispatches them.
  void SetRelativeToggle(bool enabled);
  bool RelativeTogglePending(WPARAM generation) const;
  // desktop-switch-v1: [window] is in front, or no longer. Meanwhile
  // Ctrl+Alt+Shift+Tab is taken from Windows there also while no capture is on
  // (the toolbar is in use, the connection has ended, a question is open, or
  // it is the list of desktops).
  static void WatchSwitchKeys(HWND window, bool in_front);
  // How long a key waited for the window thread at most, since the last asking.
  DWORD TakeLongestWait();
 private:
  friend struct RemoteInputTestPeer;
  friend class KeyboardHook;
  // One keyboard, so one lock for every window's state of it. The hook's thread
  // takes it for each key: nothing slow happens under it.
  class Lock {
   public:
    Lock() { AcquireSRWLockExclusive(&keyboard_); }
    ~Lock() { ReleaseSRWLockExclusive(&keyboard_); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
   private:
    inline static SRWLOCK keyboard_ = SRWLOCK_INIT;
  };
  struct Event {
    flutter::EncodableMap value;
    bool key = false;    // a key or text; not the end of a capture
    UINT held = 0;       // the key this is a press of
    DWORD time = 0;      // when it was made
  };
  // With the lock held, on the hook's thread. True: Windows does not get it.
  bool TakeKey(WPARAM message, const KBDLLHOOKSTRUCT& key);
  bool HandleKey(WPARAM message, const KBDLLHOOKSTRUCT& key, bool foreground);
  bool HandleTextPacket(const KBDLLHOOKSTRUCT& key, bool down);
  // The Shift, Ctrl and Alt that this capture has not seen a press or release
  // of: is each still down for Windows here, as it was when the capture began?
  void AskAgain();
  static bool WindowsHas(UINT vk) { return (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0; }
  // Put in by a program of lower rights, or by the integrity check.
  static bool NotTheUsers(const KBDLLHOOKSTRUCT& key);
  void EmitText(uint32_t scalar);
  void Emit(flutter::EncodableMap value, UINT held = 0);
  // [outside]: what Windows has down. [carried]: what is down without Windows
  // knowing, from the window before this one (desktop-switch-v1).
  void Begin(const std::array<bool, 256>& outside, const KeysDown& carried = {});
  bool SwitchDesktop(UINT vk, bool down);
  // The capture ends; what waits is still told, and then that it ended.
  // [left]: because the window is no longer in front, not by the user's word.
  void Release(bool left = false);
  void End(bool left);
  bool RelativeToggleCurrent(WPARAM generation) const {
    return relative_toggle_ && generation == relative_toggle_generation_;
  }
  // On the window thread, without the lock. Not all: what was clicked before a
  // key that waited long comes first.
  void Deliver(bool all);
  bool InputBefore(DWORD time);
  static LRESULT CALLBACK MailProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);

  // Under the lock; captured_ is read without it.
  HWND window_ = nullptr;
  std::atomic<bool> captured_ = false;
  std::array<bool, 256> pressed_{};
  // Down for Windows here when capture began: the press went to Windows, so
  // the first release goes there too, or Windows keeps the key down.
  std::array<bool, 256> outside_{};
  // A press or a release came here since: what the key is, its events say.
  KeysDown seen_{};
  inline static bool (*windows_has_)(UINT) = &WindowsHas;  // the tests stand in for Windows
  // Of those, the ones whose press another window's capture kept from Windows
  // (desktop-switch-v1): their release does not go there either.
  KeysDown carried_{};
  bool came_back_ = false;
  ReturningKeys returning_;
  uintptr_t relative_toggle_generation_ = 0;
  bool relative_toggle_ = false, toggle_held_ = false;
  bool text_input_enabled_ = false;
  uint16_t text_high_surrogate_ = 0;
  DWORD key_time_ = 0;
  std::deque<Event> waiting_;
  HWND mail_ = nullptr;  // where the hook's thread says that something waits

  // Of the window thread alone.
  int delivering_ = 0;  // a key, or what was put in before it
  DWORD longest_wait_ = 0;
  Callback callback_;
};
}
#endif
