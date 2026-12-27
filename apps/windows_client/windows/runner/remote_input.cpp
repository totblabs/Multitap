#include "remote_input.h"
#include "drag_out_state.h"
#include <algorithm>
#include <utility>
namespace multitap {
using V = flutter::EncodableValue;
namespace {
constexpr UINT kSync = WM_APP + 1, kMail = WM_APP + 2;
// As Windows itself counts a window that does not answer.
constexpr DWORD kStuckMs = 5000;
struct Modifier { UINT vk; int32_t scan; bool extended; };
constexpr Modifier kModifiers[] = {
    {VK_LSHIFT, 0x2a, false}, {VK_RSHIFT, 0x36, false},
    {VK_LCONTROL, 0x1d, false}, {VK_RCONTROL, 0x1d, true},
    {VK_LMENU, 0x38, false}, {VK_RMENU, 0x38, true}};
flutter::EncodableMap KeyEvent(UINT vk, int32_t scan, bool down, bool extended) {
  return {{V("type"), V("input")}, {V("event"), V("key")}, {V("vk"), V(static_cast<int32_t>(vk))},
          {V("scan"), V(scan)}, {V("down"), V(down)}, {V("extended"), V(extended)}};
}
}  // namespace

// The hook and its thread, kept for the life of the process: the thread takes
// a key and returns, and is never busy with anything else.
class KeyboardHook {
  using Lock = RemoteInput::Lock;

 public:
  static KeyboardHook& Get() { static auto* const hook = new KeyboardHook; return *hook; }
  // On the window thread, without the lock. True once keys go to `input`.
  bool Install(RemoteInput* input) {
    if (!Start()) return false;
    uint64_t serial = 0;
    { Lock lock; wanted_ = input; serial = ++serial_; }
    if (PostThreadMessageW(thread_id_, kSync, 0, 0)) {
      const ULONGLONG until = GetTickCount64() + 2000;
      for (;;) {
        const ULONGLONG now = GetTickCount64();
        WaitForSingleObject(settled_event_, now < until ? static_cast<DWORD>(until - now) : 0);
        Lock lock;
        if (settled_ >= serial || now >= until) break;
      }
    }
    Lock lock;
    if (active_ == input) return true;
    Remove(input);
    return false;
  }
  // With the lock, on either thread. No key goes to `input` from here on.
  void Remove(const RemoteInput* input) {
    if (wanted_ != input && active_ != input) return;
    wanted_ = active_ = nullptr;
    ++serial_;
    PostThreadMessageW(thread_id_, kSync, 0, 0);
  }
  // With the lock: the window keys go to now.
  RemoteInput* active() const { return active_; }
  // With the lock: the shortcut of desktop-switch-v1 was pressed. The hook
  // stays until its keys are up, or the next window's capture has them.
  void Carry(const KeysDown& down, HWND window) {
    if (thread_id_) carried_.Begin(down, window, GetTickCount());
  }
  void Watch(HWND window, bool in_front) {
    if (in_front ? !Start() : !thread_id_) return;
    Lock lock;
    if (in_front == (watched_ == window)) return;
    watched_ = in_front ? window : nullptr;
    ++serial_;
    PostThreadMessageW(thread_id_, kSync, 0, 0);
  }

 private:
  KeyboardHook() = default;
  bool Start() {
    if (thread_id_) return true;
    if (!settled_event_) settled_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!settled_event_) return false;
    DWORD id = 0;
    const HANDLE thread = CreateThread(nullptr, 0, [](void* self) -> DWORD {
      static_cast<KeyboardHook*>(self)->Run();
      return 0;
    }, this, 0, &id);
    if (!thread) return false;
    SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST);
    // Run() tells that it can be posted to.
    WaitForSingleObject(settled_event_, INFINITE);
    CloseHandle(thread);
    thread_id_ = id;
    return true;
  }
  void Run() {
    MSG message{};
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    SetEvent(settled_event_);
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (message.hwnd == nullptr && message.message == kSync) Sync();
      else DispatchMessageW(&message);
    }
  }
  void Sync() {
    RemoteInput* wanted = nullptr;
    uint64_t serial = 0;
    bool begins = false, needed = false;
    {
      Lock lock;
      serial = serial_;
      if (serial == settled_) return;
      wanted = wanted_;
      begins = wanted && active_ != wanted;
      needed = wanted || watched_ || carried_.any();
    }
    // Put in anew for each capture: the hook set last is asked first. The old
    // one goes after the new one is in, so that no key passes between them.
    if (begins || needed != (hook_ != nullptr)) {
      const HHOOK old = std::exchange(hook_, nullptr);
      if (needed) hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, Hook, GetModuleHandleW(nullptr), 0);
      if (old) UnhookWindowsHookEx(old);
    }
    std::array<bool, 256> outside{};
    if (begins) {
      // Read once the hook is in: from here every key event waits for this
      // thread, so this is what went down before; all but a key on its way
      // just now, which Windows has not counted yet (AskAgain).
      if (hook_) for (size_t vk = 1; vk < outside.size(); ++vk) {
        outside[vk] = (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
      }
    }
    {
      Lock lock;
      if (serial == serial_ && begins && hook_) { active_ = wanted; wanted->Begin(outside, carried_.TakeDown(GetTickCount())); }
      settled_ = serial;
    }
    SetEvent(settled_event_);
  }
  static LRESULT CALLBACK Hook(int code, WPARAM message, LPARAM data) {
    if (code >= 0) {
      const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
      Lock lock;
      if (RemoteInput* const input = Get().active_) { if (input->TakeKey(message, key)) return 1; }
      else if (Get().BetweenWindows(message, key)) return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
  }
  // With the lock, on the hook's thread, while no window has the keys: is it
  // the shortcut of desktop-switch-v1, or a key it left down? True: Windows
  // does not get it.
  bool BetweenWindows(WPARAM message, const KBDLLHOOKSTRUCT& key) {
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool tab = watched_ && down && key.vkCode == VK_TAB;
    if (!(carried_.any() || tab) || RemoteInput::NotTheUsers(key)) return false;
    KeysDown windows{};
    for (const int vk : {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT})
      windows[static_cast<size_t>(vk)] = (GetAsyncKeyState(vk) & 0x8000) != 0;
    if (carried_.any()) {
      const HWND window = carried_.window();
      const auto take = carried_.Key(key.vkCode, down, windows, GetTickCount());
      if (take == CarriedKeys::Take::kSwitch) PostMessageW(window, kNextDesktopMessage, 0, 0);
      if (!carried_.any() && !wanted_ && !watched_) {
        ++serial_;
        PostThreadMessageW(thread_id_, kSync, 0, 0);
      }
      if (take != CarriedKeys::Take::kPass) return true;
    }
    // Windows has the three down here, and gets their releases. Not a Tab that
    // was down before them.
    if (!tab || carried_.any() || !SwitchModifiersDown(windows) || (GetAsyncKeyState(VK_TAB) & 0x8000) ||
        GetAncestor(GetForegroundWindow(), GA_ROOT) != watched_) return false;
    KeysDown held{};
    held[VK_TAB] = true;
    carried_.Begin(held, watched_, GetTickCount());
    PostMessageW(watched_, kNextDesktopMessage, 0, 0);
    return true;
  }
  HANDLE settled_event_ = nullptr;
  DWORD thread_id_ = 0;
  HHOOK hook_ = nullptr;  // of its thread alone
  // Under the lock.
  RemoteInput* wanted_ = nullptr;
  RemoteInput* active_ = nullptr;
  CarriedKeys carried_;
  HWND watched_ = nullptr;  // the window in front that knows the shortcut
  uint64_t serial_ = 0, settled_ = 0;
};

RemoteInput::~RemoteInput() {
  Capture(nullptr, false);
  HWND mail = nullptr;
  { Lock lock; mail = std::exchange(mail_, nullptr); }
  if (mail) DestroyWindow(mail);
}
void RemoteInput::SetTextInputEnabled(bool enabled) {
  Lock lock;
  if (enabled != text_input_enabled_) text_high_surrogate_ = 0;
  text_input_enabled_ = enabled;
}
void RemoteInput::SetRelativeToggle(bool enabled) {
  Lock lock;
  if (relative_toggle_ != enabled) ++relative_toggle_generation_;
  relative_toggle_ = enabled;
}
bool RemoteInput::RelativeTogglePending(WPARAM generation) const {
  Lock lock;
  return captured_ && RelativeToggleCurrent(generation);
}
void RemoteInput::WatchSwitchKeys(HWND window, bool in_front) { KeyboardHook::Get().Watch(window, in_front); }
DWORD RemoteInput::TakeLongestWait() { return std::exchange(longest_wait_, 0); }
void RemoteInput::End(bool left) {
  {
    Lock lock;
    // Ended by what a key or an earlier click led to: the rest belongs to nobody.
    if (delivering_) waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), [](const Event& event) { return event.key; }), waiting_.end());
    Release(left);
  }
  Deliver(true);
}
void RemoteInput::Leave() { End(true); }
void RemoteInput::Used() {
  Lock lock;
  returning_.End();
}
bool RemoteInput::Capture(HWND window, bool enabled, bool came_back) {
  if (!enabled) {
    End(false);
    return true;
  }
  // An end that the hook's thread found is told before a new beginning.
  Deliver(true);
  if (captured()) {
    if (!came_back) Used();
    return true;
  }
  if (!window || GetAncestor(GetForegroundWindow(), GA_ROOT) != GetAncestor(window, GA_ROOT)) return false;
  RemoteInput* other = nullptr;
  { Lock lock; other = KeyboardHook::Get().active(); }
  if (other && other != this) other->Leave();
  if (!mail_) {
    WNDCLASSW type{};
    type.lpfnWndProc = MailProc;
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpszClassName = L"MultitapRemoteInputMail";
    RegisterClassW(&type);  // fails when it is there already
    const HWND mail = CreateWindowExW(0, type.lpszClassName, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
    if (!mail) return false;
    SetWindowLongPtrW(mail, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    Lock lock;
    mail_ = mail;
  }
  { Lock lock; window_ = window; came_back_ = came_back; }
  return KeyboardHook::Get().Install(this);
}
void RemoteInput::Begin(const std::array<bool, 256>& outside, const KeysDown& carried) {
  ++relative_toggle_generation_;
  pressed_.fill(false);
  outside_ = outside;
  carried_ = carried;
  seen_.fill(false);
  for (size_t vk = 0; vk < carried.size(); ++vk) outside_[vk] = outside_[vk] || carried[vk];
  toggle_held_ = false;
  returning_.Begin(came_back_, outside_[VK_LMENU] ? VK_LMENU : outside_[VK_RMENU] ? VK_RMENU : 0);
  captured_ = true;
}
void RemoteInput::Release(bool left) {
  ++relative_toggle_generation_;
  pressed_.fill(false);
  outside_.fill(false);
  carried_.fill(false);
  seen_.fill(false);
  toggle_held_ = false;
  text_input_enabled_ = false;
  text_high_surrogate_ = 0;
  if (!captured_) return;
  captured_ = false;
  KeyboardHook::Get().Remove(this);
  waiting_.push_back({{{V("type"), V("input.reset")}}});
  flutter::EncodableMap ended{{V("type"), V("capture.released")}};
  if (left) ended[V("left")] = V(true);
  waiting_.push_back({std::move(ended)});
  if (mail_) PostMessageW(mail_, kMail, 0, 0);
}
bool RemoteInput::TakeKey(WPARAM message, const KBDLLHOOKSTRUCT& key) {
  key_time_ = std::max<DWORD>(GetTickCount(), 1);
  return HandleKey(message, key, GetAncestor(GetForegroundWindow(), GA_ROOT) == GetAncestor(window_, GA_ROOT));
}
void RemoteInput::Emit(flutter::EncodableMap value, UINT held) {
  waiting_.push_back({std::move(value), true, held, key_time_});
  if (mail_) PostMessageW(mail_, kMail, 0, 0);
}
void RemoteInput::Deliver(bool all) {
  for (;;) {
    DWORD time = 0;
    {
      Lock lock;
      if (waiting_.empty()) break;
      time = waiting_.front().time;
    }
    const DWORD waited = time ? GetTickCount() - time : 0;
    if (!all && time && InputBefore(time)) continue;
    Event event;
    {
      Lock lock;
      // Looking at the mouse can end the capture and tell everything.
      if (waiting_.empty()) break;
      event = std::move(waiting_.front());
      waiting_.pop_front();
    }
    longest_wait_ = std::max(longest_wait_, waited);
    ++delivering_;
    callback_(std::move(event.value));
    --delivering_;
  }
}
// This thread was busy, and Windows hands out what was posted before what was
// put in. A click made before the key goes before it: text belongs where the
// click put it. The first and the last message are those of the mouse (its raw
// movement too), pen and touch; what else lies between them is not input, which
// PM_QS_INPUT leaves alone, or a key this hook did not take.
bool RemoteInput::InputBefore(DWORD time) {
  // A window moved or sized by its frame and an open menu read the mouse in a
  // loop of their own, which must see each message itself.
  GUITHREADINFO gui{};
  gui.cbSize = sizeof(gui);
  if (!GetGUIThreadInfo(GetCurrentThreadId(), &gui) ||
      (gui.flags & (GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE))) return false;
  MSG input{};
  // This can bring the news that another window is in front: what was typed
  // before that is told (Capture).
  if (!PeekMessageW(&input, nullptr, WM_INPUT, WM_POINTERROUTEDRELEASED, PM_NOREMOVE | PM_QS_INPUT) ||
      static_cast<LONG>(time - input.time) <= 0) return false;
  ++delivering_;
  if (PeekMessageW(&input, nullptr, WM_INPUT, WM_POINTERROUTEDRELEASED, PM_REMOVE | PM_QS_INPUT)) {
    TranslateMessage(&input);
    DispatchMessageW(&input);
  }
  --delivering_;
  return true;
}
LRESULT CALLBACK RemoteInput::MailProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == kMail) {
    if (auto* const self = reinterpret_cast<RemoteInput*>(GetWindowLongPtrW(window, GWLP_USERDATA))) self->Deliver(false);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
// desktop-switch-v1: true when the key belongs to the shortcut, and stays here.
bool RemoteInput::SwitchDesktop(UINT vk, bool down) {
  if (carried_[vk] && !pressed_[vk]) {
    // Down since the window before this one, and never told to this desktop.
    if (!down) { carried_[vk] = outside_[vk] = false; return true; }
    if (vk == VK_TAB) return true;  // the Tab that led here, still held
  }
  if (vk != VK_TAB || !down || pressed_[VK_TAB]) return false;
  KeysDown held{}, kept{};
  for (const UINT key : {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT}) {
    held[key] = pressed_[key] || outside_[key];
    // Windows has the others down itself.
    kept[key] = held[key] && (carried_[key] || !outside_[key]);
  }
  if (!SwitchModifiersDown(held)) return false;
  kept[VK_TAB] = true;
  const HWND window = GetAncestor(window_, GA_ROOT);
  KeyboardHook::Get().Carry(kept, window);
  Release(true);
  PostMessageW(window, kNextDesktopMessage, 0, 0);
  return true;
}
bool RemoteInput::NotTheUsers(const KBDLLHOOKSTRUCT& key) {
  return (key.flags & LLKHF_LOWER_IL_INJECTED) ||
      ((key.flags & LLKHF_INJECTED) && key.dwExtraInfo == ULONG_PTR(0x54425141));
}
// Windows counts a key only after every hook is through with it. The Alt that
// was let go of as a capture began still read as down, and its release had
// gone by: the next key told the desktop that Alt is down, and nothing ever
// told it that it is up (Ctrl+Alt+Shift+Tab from the list, 2026-12-27). So
// what was pressed before is asked of Windows with each key.
void RemoteInput::AskAgain() {
  for (const auto& one : kModifiers) {
    if (seen_[one.vk] || carried_[one.vk]) continue;
    const bool down = windows_has_(one.vk);
    if (down == outside_[one.vk]) continue;
    outside_[one.vk] = down;
    const bool alt = one.vk == VK_LMENU || one.vk == VK_RMENU;
    if (down) {
      if (alt) returning_.Key(one.vk, true);
      continue;
    }
    if (alt) returning_.Up(one.vk);
    if (std::exchange(pressed_[one.vk], false)) Emit(KeyEvent(one.vk, one.scan, false, one.extended));
  }
}
bool RemoteInput::HandleKey(WPARAM message, const KBDLLHOOKSTRUCT& key, bool foreground) {
  // A foreground nested client receives legitimate outer Host SendInput.
  // Keep lower-integrity and explicitly marked integrity-QA input excluded.
  // The QA marker is not provenance for unmarked same-PC network feedback.
  if (NotTheUsers(key)) {
    // What it does to a key here is nothing for the desktop.
    if (key.vkCode < seen_.size()) seen_[key.vkCode] = true;
    return false;
  }
  if (message != WM_KEYDOWN && message != WM_SYSKEYDOWN &&
      message != WM_KEYUP && message != WM_SYSKEYUP) return false;
  if (!foreground) { Release(true); return false; }
  const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
  // The window thread does not answer: Windows gets the keyboard back, so that
  // Alt+Tab and Ctrl+Shift+Esc work. A key the desktop has down comes up there.
  if (!waiting_.empty() && waiting_.front().time && key_time_ - waiting_.front().time >= kStuckMs &&
      (key.vkCode >= pressed_.size() || !pressed_[key.vkCode])) {
    if (key.vkCode < outside_.size()) { outside_[key.vkCode] = down; carried_[key.vkCode] = false; seen_[key.vkCode] = true; }
    return false;
  }
  if (key.vkCode == VK_PACKET) { returning_.End(); return HandleTextPacket(key, down); }
  // Ordinary editing/modifier keys interrupt a partial Unicode scalar.
  text_high_surrogate_ = 0;
  if (key.vkCode == 0 || key.vkCode >= pressed_.size()) return false;
  AskAgain();
  seen_[key.vkCode] = true;
  if (SwitchDesktop(key.vkCode, down)) return true;
  // Dedicated Korean language keys can arrive as a break-only F2/F1 event.
  // Sending that release alone cannot perform the Host's semantic IME action.
  // Complete only this exact unpaired shape; paired 101-key Right Alt/Ctrl,
  // ordinary orphan releases and every other VK/scan retain their own meaning.
  if (!down && !pressed_[key.vkCode] &&
      ((key.vkCode == VK_HANGUL && key.scanCode == 0xf2) ||
       (key.vkCode == VK_HANJA && key.scanCode == 0xf1))) {
    auto make = key;
    make.flags &= ~DWORD(LLKHF_UP);
    HandleKey(message == WM_SYSKEYUP ? WM_SYSKEYDOWN : WM_KEYDOWN, make, true);
  }
  // come-back-keys-v1: Alt+Tab leads away again. Alt by itself is told below,
  // as a press before its release.
  const auto returning = returning_.Key(key.vkCode, down);
  if (returning == ReturningKeys::Take::kToWindows) {
    outside_[key.vkCode] = down;
    carried_[key.vkCode] = false;
    return false;
  }
  const bool alone = returning == ReturningKeys::Take::kAltAlone;
  // Shift, Ctrl and Alt down before capture went to Windows, not the desktop.
  // A key pressed with them tells the desktop first: Ctrl held in a PC
  // program, then V here, pastes there. Alone they are never pressed there.
  if (down || alone) for (const auto& held : kModifiers) {
    if ((held.vk == key.vkCode) != alone || !outside_[held.vk] || pressed_[held.vk]) continue;
    pressed_[held.vk] = true;
    Emit(KeyEvent(held.vk, held.scan, true, held.extended));
  }
  // WH_KEYBOARD_LL runs before Windows updates GetAsyncKeyState. Track the
  // captured stream itself, including left/right modifier release and repeats.
  const bool was_down = pressed_[key.vkCode];
  pressed_[key.vkCode] = down;
  if (down && key.vkCode == VK_ESCAPE && drags_under_way) drag_escaped = true;
  // Pressed before capture: the release is sent and also passed on. A press
  // that was on its way as the capture began is known to Windows alone.
  const bool to_windows = !down && !carried_[key.vkCode] && (outside_[key.vkCode] || windows_has_(key.vkCode));
  if (!down) outside_[key.vkCode] = carried_[key.vkCode] = false;
  const bool ctrl = pressed_[VK_CONTROL] || pressed_[VK_LCONTROL] || pressed_[VK_RCONTROL];
  const bool alt = pressed_[VK_MENU] || pressed_[VK_LMENU] || pressed_[VK_RMENU];
  const bool shift = pressed_[VK_SHIFT] || pressed_[VK_LSHIFT] || pressed_[VK_RSHIFT];
  // Not the key, its repeats or its release reach the remote.
  if (key.vkCode == 'Z' && (toggle_held_ || (down && !was_down && relative_toggle_ && ctrl && alt && shift))) {
    if (!down) toggle_held_ = false;
    else if (!toggle_held_) {
      toggle_held_ = true;
      PostMessageW(GetAncestor(window_, GA_ROOT), kRelativeMouseToggleMessage,
                   relative_toggle_generation_, 0);
    }
    return !to_windows;
  }
  if (down && ctrl && alt && ((shift && key.vkCode == VK_F12) || key.vkCode == VK_DELETE)) {
    const bool release_key = key.vkCode == VK_F12;
    Release();
    if (release_key) PostMessageW(GetAncestor(window_, GA_ROOT), WM_APP + 180, 0, 0);
    return release_key;
  }
  // A Host injects the scan code, with E0 before it when "extended" is set. The hook's
  // extended flag is the layout's mark on a key, and for three keys that is not an E0 code:
  // - NumLock (0x45) and Right Shift (0x36) carry the mark, but E0 45 and E0 36 name no key.
  //   Measured with SendInput (2026-11-24): neither toggles NumLock nor holds Shift, the
  //   plain codes do. So NumLock could not be turned on in a desktop from here, and its
  //   keypad stayed arrows (field: a PC with no keyboard of its own starts with it off).
  // - Pause reports a plain 0x45, which injected is NumLock. Its code is E1 1D 45, which no
  //   single scan code carries, so it goes by its virtual key alone (the Host keeps one
  //   sent without a scan code).
  // The keypad goes by scan code like every other key, as a keyboard on the desktop would
  // send it, and the scan code means what the desktop's NumLock says (measured: 0x4B is
  // VK_NUMPAD4 with it on, VK_LEFT with it off). The virtual key beside it is what the key
  // meant on this keyboard, so it tells this keyboard's NumLock: a Host that knows this puts
  // the desktop's NumLock there before the key, and the keypad follows the NumLock light the
  // user sees. An older Host follows the desktop's NumLock alone.
  // For that the NumLock key must act on this keyboard too: it is sent and also passed on to
  // Windows (measured: a NumLock press swallowed by a hook leaves this keyboard's NumLock as
  // it was). Sent by virtual key instead (1.1.38), the keypad showed only 5 working on one
  // desktop in the field, which was not reproduced on the development PC.
  int32_t scan = static_cast<int32_t>(key.scanCode);
  bool extended = (key.flags & LLKHF_EXTENDED) != 0;
  if (key.vkCode == VK_NUMLOCK || key.vkCode == VK_RSHIFT) extended = false;
  else if (key.vkCode == VK_PAUSE) { scan = 0; extended = false; }
  // A repeat while the press itself still waits is not told: what a held key did
  // during a pause must not come down all at once after it.
  const bool piled = down && was_down && !waiting_.empty() && waiting_.back().held == key.vkCode;
  if (!piled) Emit(KeyEvent(key.vkCode, scan, down, extended), down ? key.vkCode : 0);
  return key.vkCode != VK_NUMLOCK && !to_windows;
}
bool RemoteInput::HandleTextPacket(const KBDLLHOOKSTRUCT& key, bool down) {
  // VK_PACKET scanCode is a UTF-16 unit, never a hardware scan. Do not relay
  // packet keyups, or route an unsupported packet through ordinary key input.
  if (!text_input_enabled_) { text_high_surrogate_ = 0; return true; }
  if (!down) return true;
  const auto unit = key.scanCode;
  if (unit > 0xffff || unit < 0x20 || (unit >= 0x7f && unit <= 0x9f)) {
    text_high_surrogate_ = 0;
    return true;
  }
  if (unit >= 0xd800 && unit <= 0xdbff) {
    text_high_surrogate_ = static_cast<uint16_t>(unit);
    return true;
  }
  const auto high = text_high_surrogate_;
  text_high_surrogate_ = 0;
  if (unit >= 0xdc00 && unit <= 0xdfff) {
    if (high) EmitText(0x10000u + ((uint32_t(high) - 0xd800u) << 10) + unit - 0xdc00u);
  } else {
    EmitText(unit);
  }
  return true;
}
void RemoteInput::EmitText(uint32_t scalar) {
  std::string text;
  if (scalar < 0x80) text.push_back(static_cast<char>(scalar));
  else if (scalar < 0x800) {
    text.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
    text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  } else if (scalar < 0x10000) {
    text.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
    text.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  } else {
    text.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
    text.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
    text.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
  }
  Emit({{V("type"), V("input")}, {V("event"), V("text")}, {V("text"), V(text)}});
}
}
