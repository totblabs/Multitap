// Production keyboard dispatch with substituted KBDLLHOOKSTRUCTs only.
// Never calls Capture(true), installs hooks, creates windows, changes focus or
// calls SendInput. The OS hook/own-window smoke target is deliberately separate.
#include "remote_input.h"
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace multitap {
struct RemoteInputTestPeer {
  static bool Dispatch(RemoteInput& input, UINT vk, UINT scan, bool down,
                       DWORD flags = 0, bool foreground = true,
                       bool system = false, ULONG_PTR extra = 0) {
    KBDLLHOOKSTRUCT key{};
    key.vkCode = vk;
    key.scanCode = scan;
    key.flags = flags | (down ? 0 : LLKHF_UP);
    key.dwExtraInfo = extra;
    const bool taken = Take(input, system ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP)
                                          : (down ? WM_KEYDOWN : WM_KEYUP), key, foreground);
    Deliver(input);
    return taken;
  }
  // Windows' own keys: it hears of what is not taken.
  inline static KeysDown windows{};
  static bool WindowsHas(UINT vk) { return windows[vk]; }
  static void StandInForWindows() {
    RemoteInput::windows_has_ = &WindowsHas;
    windows.fill(false);
  }
  // As on the hook's thread: the window thread has not come to it yet.
  static bool Take(RemoteInput& input, WPARAM message, const KBDLLHOOKSTRUCT& key, bool foreground = true) {
    RemoteInput::Lock lock;
    const bool taken = input.HandleKey(message, key, foreground);
    if (!taken && key.vkCode < windows.size()) windows[key.vkCode] = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    return taken;
  }
  static bool Late(RemoteInput& input, UINT vk, UINT scan, bool down) {
    KBDLLHOOKSTRUCT key{};
    key.vkCode = vk;
    key.scanCode = scan;
    key.flags = down ? 0 : LLKHF_UP;
    return Take(input, down ? WM_KEYDOWN : WM_KEYUP, key);
  }
  // The same, made at a given time.
  static bool LateAt(RemoteInput& input, DWORD time, UINT vk, UINT scan, bool down) {
    { RemoteInput::Lock lock; input.key_time_ = time; }
    const bool taken = Late(input, vk, scan, down);
    RemoteInput::Lock lock;
    input.key_time_ = 0;
    return taken;
  }
  static void Deliver(RemoteInput& input) { input.Deliver(true); }
  // A capture without a hook: what Windows has down is given.
  static void Begin(RemoteInput& input, const KeysDown& outside = {}, const KeysDown& carried = {}) {
    RemoteInput::Lock lock;
    windows = outside;
    input.Begin(outside, carried);
  }
  // come-back-keys-v1: the window is in front again, and had the keyboard.
  static void ComeBack(RemoteInput& input, const KeysDown& outside = {}) {
    RemoteInput::Lock lock;
    windows = outside;
    input.came_back_ = true;
    input.Begin(outside, {});
    input.came_back_ = false;
  }
  static bool InvalidMessage(RemoteInput& input) {
    KBDLLHOOKSTRUCT key{};
    key.vkCode = VK_HANGUL;
    key.scanCode = 0xf2;
    const bool taken = Take(input, WM_CHAR, key);
    Deliver(input);
    return taken;
  }
  static bool Held(const RemoteInput& input, UINT vk) { return input.pressed_[vk]; }
  // What Capture(true) reads from Windows: the key went down before capture.
  static void DownBeforeCapture(RemoteInput& input, UINT vk) {
    windows[vk] = input.outside_[vk] = true;
    input.seen_[vk] = false;
  }
  static bool Installed(const RemoteInput& input) { return input.captured(); }
  static WPARAM ToggleGeneration(const RemoteInput& input) {
    return input.relative_toggle_generation_;
  }
  static bool ToggleCurrent(const RemoteInput& input, WPARAM generation) {
    return input.RelativeToggleCurrent(generation);
  }
};
}

namespace {
using V = flutter::EncodableValue;
using Event = flutter::EncodableMap;
using multitap::RemoteInput;
using Peer = multitap::RemoteInputTestPeer;
int checks = 0;
void Check(bool value, const char* message) {
  ++checks;
  if (!value) throw std::runtime_error(message);
}
bool Down(const Event& event) { return std::get<bool>(event.at(V("down"))); }
int Number(const Event& event, const char* name) {
  return std::get<int32_t>(event.at(V(name)));
}
bool Extended(const Event& event) {
  return std::get<bool>(event.at(V("extended")));
}
// The end of a capture, because its window is no longer in front.
bool Left(const Event& event) {
  const auto left = event.find(V("left"));
  return left != event.end() && std::get<bool>(left->second);
}
void WireKey(const Event& event, UINT vk, UINT scan, bool down, bool extended) {
  Check(std::get<std::string>(event.at(V("type"))) == "input" &&
        std::get<std::string>(event.at(V("event"))) == "key",
        "Existing input/key wire shape changed");
  Check(event.size() == 6 && Number(event, "vk") == static_cast<int>(vk) &&
        Number(event, "scan") == static_cast<int>(scan) &&
        Down(event) == down && Extended(event) == extended,
        "Semantic VK, observed scan, direction or extended flag changed");
}

void DedicatedLanguageKeys() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_HANGUL, 0xf2},
                               std::pair<UINT, UINT>{VK_HANJA, 0xf1}}) {
    for (const bool extended : {false, true}) {
      events.clear();
      Check(Peer::Dispatch(input, vk, scan, false, extended ? LLKHF_EXTENDED : 0),
            "Dedicated release-only language action was not captured");
      Check(events.size() == 2, "Release-only action lacks exactly one make/break pair");
      WireKey(events[0], vk, scan, true, extended);
      WireKey(events[1], vk, scan, false, extended);
      Check(!Peer::Held(input, vk), "Completed IME action left a held key");
    }
    events.clear();
    Peer::Dispatch(input, vk, scan, false);
    Peer::Dispatch(input, vk, scan, false);
    Check(events.size() == 4 && Down(events[0]) && !Down(events[1]) &&
          Down(events[2]) && !Down(events[3]),
          "Two dedicated taps were lost or combined into a held key");
    events.clear();
    Peer::Dispatch(input, vk, scan, true);
    Peer::Dispatch(input, vk, scan, false);
    Check(events.size() == 2 && Down(events[0]) && !Down(events[1]),
          "Existing paired language key gained an extra toggle");
  }
  Check(!Peer::Installed(input), "Memory test acquired an OS hook");
}

// Keys whose hook report is not what a Host can inject (SendInput takes a scan code with
// or without E0): measured 2026-11-24, E0 45 and E0 36 name no key, a plain 0x45 is NumLock.
void KeysTheLayoutMarks() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  const auto tap = [&](UINT vk, UINT scan, DWORD flags) {
    events.clear();
    Check(Peer::Dispatch(input, vk, scan, true, flags) && Peer::Dispatch(input, vk, scan, false, flags) &&
          events.size() == 2, "A marked key was not captured as one press and one release");
  };
  // NumLock and Right Shift: the plain code, whether or not the hook marked them. NumLock is
  // sent and also passed on, so that this keyboard's NumLock changes with the desktop's.
  for (const DWORD flags : {DWORD(LLKHF_EXTENDED), DWORD(0)}) {
    events.clear();
    Check(!Peer::Dispatch(input, VK_NUMLOCK, 0x45, true, flags) && !Peer::Dispatch(input, VK_NUMLOCK, 0x45, false, flags) &&
          events.size() == 2, "NumLock was kept from this keyboard, or not sent");
    WireKey(events[0], VK_NUMLOCK, 0x45, true, false);
    WireKey(events[1], VK_NUMLOCK, 0x45, false, false);
    tap(VK_RSHIFT, 0x36, flags);
    WireKey(events[0], VK_RSHIFT, 0x36, true, false);
    WireKey(events[1], VK_RSHIFT, 0x36, false, false);
  }
  // Pause: by its virtual key alone, never as the scan code that is NumLock.
  tap(VK_PAUSE, 0x45, 0);
  WireKey(events[0], VK_PAUSE, 0, true, false);
  WireKey(events[1], VK_PAUSE, 0, false, false);
  // The keys whose mark is an E0 code keep it, and the others keep their code.
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_RCONTROL, 0x1d}, std::pair<UINT, UINT>{VK_DIVIDE, 0x35},
                               std::pair<UINT, UINT>{VK_SNAPSHOT, 0x37}, std::pair<UINT, UINT>{VK_CANCEL, 0x46},
                               std::pair<UINT, UINT>{VK_LEFT, 0x4b}, std::pair<UINT, UINT>{VK_RETURN, 0x1c}}) {
    tap(vk, scan, LLKHF_EXTENDED);
    WireKey(events[0], vk, scan, true, true);
    WireKey(events[1], vk, scan, false, true);
  }
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_LSHIFT, 0x2a}, std::pair<UINT, UINT>{VK_MULTIPLY, 0x37},
                               std::pair<UINT, UINT>{VK_SUBTRACT, 0x4a}, std::pair<UINT, UINT>{VK_ADD, 0x4e},
                               std::pair<UINT, UINT>{'A', 0x1e}, std::pair<UINT, UINT>{VK_F12, 0x58}}) {
    tap(vk, scan, 0);
    WireKey(events[0], vk, scan, true, false);
    WireKey(events[1], vk, scan, false, false);
  }
  // The keypad's digits and point, and what they are with NumLock off: by scan code, with the
  // virtual key this keyboard gave them (a Host reads this keyboard's NumLock from it).
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_NUMPAD7, 0x47}, std::pair<UINT, UINT>{VK_NUMPAD4, 0x4b},
                               std::pair<UINT, UINT>{VK_NUMPAD0, 0x52}, std::pair<UINT, UINT>{VK_DECIMAL, 0x53},
                               std::pair<UINT, UINT>{VK_HOME, 0x47}, std::pair<UINT, UINT>{VK_LEFT, 0x4b},
                               std::pair<UINT, UINT>{VK_CLEAR, 0x4c}, std::pair<UINT, UINT>{VK_INSERT, 0x52},
                               std::pair<UINT, UINT>{VK_DELETE, 0x53}}) {
    tap(vk, scan, 0);
    WireKey(events[0], vk, scan, true, false);
    WireKey(events[1], vk, scan, false, false);
  }
  // The same codes with the mark are the gray keys beside the keypad: unchanged.
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_HOME, 0x47}, std::pair<UINT, UINT>{VK_DELETE, 0x53},
                               std::pair<UINT, UINT>{VK_INSERT, 0x52}, std::pair<UINT, UINT>{VK_NEXT, 0x51}}) {
    tap(vk, scan, LLKHF_EXTENDED);
    WireKey(events[0], vk, scan, true, true);
    WireKey(events[1], vk, scan, false, true);
  }
  Check(!Peer::Installed(input), "Memory test acquired an OS hook");
}

void ExistingKeysAndGuards() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  // Korean 101-key semantic Right Alt/Ctrl and an ordinary Right Alt remain
  // paired physical events. Do not reinterpret an arbitrary Alt as Hangul.
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_HANGUL, 0x38},
                               std::pair<UINT, UINT>{VK_HANJA, 0x1d},
                               std::pair<UINT, UINT>{VK_RMENU, 0x38}}) {
    events.clear();
    Peer::Dispatch(input, vk, scan, true, LLKHF_EXTENDED, true, true);
    Peer::Dispatch(input, vk, scan, false, LLKHF_EXTENDED, true, true);
    Check(events.size() == 2, "Paired system key duplicated or disappeared");
    WireKey(events[0], vk, scan, true, true);
    WireKey(events[1], vk, scan, false, true);
  }
  for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_RMENU, 0x38},
                               std::pair<UINT, UINT>{VK_HANGUL, 0x38},
                               std::pair<UINT, UINT>{VK_HANJA, 0xf2},
                               std::pair<UINT, UINT>{'A', 0x1e}}) {
    events.clear();
    Peer::Dispatch(input, vk, scan, false);
    Check(events.size() == 1 && !Down(events[0]),
          "Unknown or ordinary orphan release invented a press");
  }
  events.clear();
  for (int i = 0; i < 3; ++i) Peer::Dispatch(input, 'A', 0x1e, true);
  Peer::Dispatch(input, 'A', 0x1e, false);
  Check(events.size() == 4 && !Peer::Held(input, 'A'), "Ordinary repeat/pairing changed");
  events.clear();
  for (const auto [flags, extra] : {
         std::pair<DWORD, ULONG_PTR>{LLKHF_INJECTED, 0x54425141},
         std::pair<DWORD, ULONG_PTR>{LLKHF_LOWER_IL_INJECTED, 0}}) {
    Check(!Peer::Dispatch(input, VK_HANGUL, 0xf2, false, flags, true, false, extra),
          "QA or lower-integrity input bypassed the exclusion");
  }
  Check(!Peer::InvalidMessage(input) && events.empty(), "Non-key hook message emitted input");
  Check(!Peer::Dispatch(input, 0, 0xf2, false) &&
        !Peer::Dispatch(input, 256, 0xf2, false) && events.empty(),
        "Out-of-range VK entered the key state");
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_RCONTROL, 0x1d, true, LLKHF_EXTENDED);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, false);
  Check(!Peer::Held(input, VK_LCONTROL) && Peer::Held(input, VK_RCONTROL),
        "Sided modifier release cleared the other Ctrl");
  events.clear();
  Check(!Peer::Dispatch(input, VK_HANGUL, 0xf2, false, 0, false) &&
        events.empty() && !Peer::Held(input, VK_RCONTROL),
        "Background language release bypassed focus reset");
  input.Capture(nullptr, false); // No installed hook: state-only reset.
  events.clear();
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_LMENU, 0x38, true);
  Check(!Peer::Dispatch(input, VK_DELETE, 0x53, true, LLKHF_EXTENDED) &&
        events.size() == 2, "Secure attention was forwarded as ordinary input");
  Check(!Peer::Installed(input), "Memory guards installed an OS hook");
}

int ToggleMessages() {
  MSG message{};
  int count = 0;
  while (PeekMessageW(&message, reinterpret_cast<HWND>(-1), multitap::kRelativeMouseToggleMessage,
                      multitap::kRelativeMouseToggleMessage, PM_REMOVE)) ++count;
  return count;
}

// relative-mouse-v1: Ctrl+Alt+Shift+Z stays here only while armed.
void RelativeToggle() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  const auto modifiers = [&](bool down) {
    Peer::Dispatch(input, VK_LCONTROL, 0x1d, down);
    Peer::Dispatch(input, VK_LMENU, 0x38, down);
    Peer::Dispatch(input, VK_LSHIFT, 0x2a, down);
  };
  ToggleMessages();
  // Not armed: every key reaches the remote exactly as before.
  modifiers(true);
  Check(Peer::Dispatch(input, 'Z', 0x2c, true) && Peer::Dispatch(input, 'Z', 0x2c, false), "Unarmed Z was not consumed for the remote");
  modifiers(false);
  Check(events.size() == 8 && ToggleMessages() == 0, "Unarmed Ctrl+Alt+Shift+Z changed");
  WireKey(events[3], 'Z', 0x2c, true, false);
  WireKey(events[4], 'Z', 0x2c, false, false);
  events.clear();
  // Armed: the modifiers go on, Z never reaches the remote, one toggle.
  input.SetRelativeToggle(true);
  modifiers(true);
  Check(Peer::Dispatch(input, 'Z', 0x2c, true), "The toggle was not consumed");
  Check(ToggleMessages() == 1, "Toggle waited for a key release instead of the first Z keydown");
  for (int i = 0; i < 3; ++i) Check(Peer::Dispatch(input, 'Z', 0x2c, true), "A toggle repeat was not consumed");
  Check(Peer::Dispatch(input, 'Z', 0x2c, false), "The toggle release was not consumed");
  modifiers(false);
  Check(events.size() == 6 && ToggleMessages() == 0, "Z reached the remote or toggled twice");
  for (int i = 0; i < 3; ++i) {
    Check(Down(events[i]) && !Down(events[i + 3]) &&
          Number(events[i], "vk") == Number(events[i + 3], "vk"),
          "The shortcut left a remote modifier pressed");
  }
  for (const auto& event : events) Check(Number(event, "vk") != 'Z', "Z reached the remote");
  events.clear();
  // Releasing a modifier before Z and then auto-repeating Z still means the
  // same physical press. Only a fresh Z make/break pair can toggle again.
  modifiers(true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  modifiers(false);
  for (int i = 0; i < 3; ++i) Peer::Dispatch(input, 'Z', 0x2c, true);
  Check(ToggleMessages() == 1 && events.size() == 6,
        "Modifier release or Z repeat toggled more than once");
  Peer::Dispatch(input, 'Z', 0x2c, false);
  modifiers(true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  Check(ToggleMessages() == 1, "A new physical Z press did not toggle immediately");
  Peer::Dispatch(input, 'Z', 0x2c, false);
  modifiers(false);
  Check(events.size() == 12 && !Peer::Held(input, VK_LCONTROL) &&
        !Peer::Held(input, VK_LMENU) && !Peer::Held(input, VK_LSHIFT),
        "Repeated toggles lost a modifier release");
  events.clear();
  // Armed, but not the whole chord.
  Peer::Dispatch(input, 'Z', 0x2c, true);
  Peer::Dispatch(input, 'Z', 0x2c, false);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  Peer::Dispatch(input, 'Z', 0x2c, false);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, false);
  Check(events.size() == 6 && ToggleMessages() == 0, "Z or Ctrl+Z stopped reaching the remote");
  events.clear();
  // A Z press already forwarded to the VM must keep its release there. Adding
  // modifiers while Z is held cannot turn an auto-repeat into a fresh chord.
  Peer::Dispatch(input, 'Z', 0x2c, true);
  modifiers(true);
  for (int i = 0; i < 3; ++i) Peer::Dispatch(input, 'Z', 0x2c, true);
  Peer::Dispatch(input, 'Z', 0x2c, false);
  modifiers(false);
  Check(ToggleMessages() == 0 && events.size() == 11,
        "An already-held Z repeat became a shortcut and swallowed its remote release");
  WireKey(events[0], 'Z', 0x2c, true, false);
  WireKey(events[7], 'Z', 0x2c, false, false);
  Check(!Peer::Held(input, 'Z'), "The forwarded Z stayed pressed");
  events.clear();
  // Disarmed while held: its release still stays here.
  modifiers(true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  input.SetRelativeToggle(false);
  Peer::Dispatch(input, 'Z', 0x2c, false);
  modifiers(false);
  Check(events.size() == 6 && ToggleMessages() == 1, "An orphan Z release reached the remote");
  events.clear();
  // A capture reset forgets the held key.
  input.SetRelativeToggle(true);
  modifiers(true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  input.Capture(nullptr, false);
  input.SetRelativeToggle(false);
  events.clear();
  Peer::Dispatch(input, 'Z', 0x2c, false);
  Check(events.size() == 1 && ToggleMessages() == 1, "A reset left the key swallowed");
}

void RelativeToggleQueueOwnership() {
  RemoteInput input([](auto) {});
  input.SetRelativeToggle(true);
  const auto first = Peer::ToggleGeneration(input);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_LMENU, 0x38, true);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, true);
  Peer::Dispatch(input, 'Z', 0x2c, true);
  MSG queued{};
  Check(PeekMessageW(&queued, reinterpret_cast<HWND>(-1),
                    multitap::kRelativeMouseToggleMessage,
                    multitap::kRelativeMouseToggleMessage, PM_REMOVE) &&
        queued.wParam == first,
        "Posted shortcut did not carry its capture/arming epoch");
  Check(Peer::ToggleCurrent(input, first), "An armed toggle did not own its epoch");
  Check(!input.RelativeTogglePending(first), "No keyboard capture admitted a queued toggle");
  input.SetRelativeToggle(true);
  Check(Peer::ToggleCurrent(input, first), "An unchanged arm invalidated a current chord");
  input.SetRelativeToggle(false);
  Check(!Peer::ToggleCurrent(input, first), "Disarming admitted a queued chord");
  input.SetRelativeToggle(true);
  Check(!Peer::ToggleCurrent(input, first), "Rearming revived an old queued chord");
  const auto rearmed = Peer::ToggleGeneration(input);
  Check(Peer::ToggleCurrent(input, rearmed), "A fresh arming epoch was rejected");
  input.Capture(nullptr, false);
  Check(!Peer::ToggleCurrent(input, rearmed), "Capture release admitted its old queued chord");
  Check(!Peer::Installed(input), "Queue ownership test installed an OS hook");
}

void ReentrantCaptureReturn() {
  std::vector<Event> events;
  RemoteInput* current = nullptr;
  bool returnOnMake = true;
  RemoteInput input([&](auto event) {
    events.push_back(std::move(event));
    if (returnOnMake && Number(events.back(), "vk") == VK_HANGUL && Down(events.back())) {
      returnOnMake = false;
      current->Capture(nullptr, false); // No OS hook was installed.
      Peer::Dispatch(*current, 'B', 0x30, true);
    }
  });
  current = &input;
  Check(Peer::Dispatch(input, VK_HANGUL, 0xf2, false), "Returning action was not consumed");
  Check(events.size() == 2 && Number(events[0], "vk") == VK_HANGUL && Down(events[0]) &&
        Number(events[1], "vk") == 'B' && Down(events[1]),
        "Old language release escaped after capture returned to a successor");
  Check(!Peer::Held(input, VK_HANGUL) && Peer::Held(input, 'B'),
        "Old action changed the successor key state");
  Peer::Dispatch(input, 'B', 0x30, false);
  Check(events.size() == 3 && !Down(events.back()) && !Peer::Held(input, 'B'),
        "Successor key lost its matching release");
}
}

// Keys Windows had down when capture began: their press went to Windows.
void KeysDownBeforeCapture() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  // Ctrl+C in a PC program, Ctrl still down, then V here: the desktop is told
  // of Ctrl first, so it pastes.
  Peer::DownBeforeCapture(input, VK_LCONTROL);
  Check(Peer::Dispatch(input, 'V', 0x2f, true), "V was not captured");
  Check(events.size() == 2, "Ctrl down before capture was not told before V");
  WireKey(events[0], VK_LCONTROL, 0x1d, true, false);
  WireKey(events[1], 'V', 0x2f, true, false);
  Check(Peer::Dispatch(input, 'V', 0x2f, false), "V release was not captured");
  // Its release reaches the desktop, and Windows here, which had its press.
  events.clear();
  Check(!Peer::Dispatch(input, VK_LCONTROL, 0x1d, false), "Ctrl release was kept from Windows");
  Check(events.size() == 1, "Ctrl release was not told to the desktop");
  WireKey(events[0], VK_LCONTROL, 0x1d, false, false);
  Check(!Peer::Held(input, VK_LCONTROL), "Ctrl stayed down");
  // Pressed again here, it is an ordinary captured key.
  Check(Peer::Dispatch(input, VK_LCONTROL, 0x1d, true) &&
        Peer::Dispatch(input, VK_LCONTROL, 0x1d, false), "A later Ctrl reached Windows");

  // Each side is told with its own scan code and extended mark.
  struct Side { UINT vk, scan; bool extended; };
  for (const Side side : {Side{VK_RCONTROL, 0x1d, true}, Side{VK_RMENU, 0x38, true},
                          Side{VK_RSHIFT, 0x36, false}, Side{VK_LSHIFT, 0x2a, false},
                          Side{VK_LMENU, 0x38, false}}) {
    events.clear();
    Peer::DownBeforeCapture(input, side.vk);
    Check(Peer::Dispatch(input, 'X', 0x2d, true), "X was not captured");
    Check(events.size() == 2, "A modifier down before capture was not told before X");
    WireKey(events[0], side.vk, side.scan, true, side.extended);
    Peer::Dispatch(input, 'X', 0x2d, false);
    Check(!Peer::Dispatch(input, side.vk, side.scan, false, side.extended ? LLKHF_EXTENDED : 0),
          "A modifier release was kept from Windows");
    Check(!Peer::Held(input, side.vk), "A modifier stayed down");
  }

  // Alone, Alt is never pressed on the desktop (its menu would open there);
  // its release still reaches Windows here.
  events.clear();
  Peer::DownBeforeCapture(input, VK_LMENU);
  Check(!Peer::Dispatch(input, VK_LMENU, 0x38, false, 0, true, true), "Lone Alt release was kept from Windows");
  Check(events.size() == 1 && !Down(events[0]), "Lone Alt was pressed on the desktop");

  // Other keys down before capture are not told; their release reaches Windows.
  events.clear();
  Peer::DownBeforeCapture(input, VK_LWIN);
  Peer::DownBeforeCapture(input, 'A');
  Check(Peer::Dispatch(input, 'X', 0x2d, true) && events.size() == 1,
        "A key other than Shift, Ctrl or Alt was told to the desktop");
  Peer::Dispatch(input, 'X', 0x2d, false);
  Check(!Peer::Dispatch(input, 'A', 0x1e, false) &&
        !Peer::Dispatch(input, VK_LWIN, 0x5b, false, LLKHF_EXTENDED),
        "A key release was kept from Windows");

  // Its own repeat tells the desktop once, as an ordinary press.
  events.clear();
  Peer::DownBeforeCapture(input, VK_LSHIFT);
  Check(Peer::Dispatch(input, VK_LSHIFT, 0x2a, true) && events.size() == 1, "Shift repeat was told twice");
  Check(!Peer::Dispatch(input, VK_LSHIFT, 0x2a, false), "Shift release after its repeat was kept from Windows");

  // Z down before capture whose repeat makes the mouse-lock chord: the chord
  // keeps the key, but its release still reaches Windows.
  input.SetRelativeToggle(true);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_LMENU, 0x38, true, 0, true, true);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, true);
  Peer::DownBeforeCapture(input, 'Z');
  events.clear();
  Check(Peer::Dispatch(input, 'Z', 0x2c, true) && events.empty(), "Mouse-lock chord Z reached the desktop");
  Check(!Peer::Dispatch(input, 'Z', 0x2c, false) && events.empty(),
        "Z release after the chord was kept from Windows");
  Check(ToggleMessages() == 1, "Mouse-lock chord did not toggle once");
  input.SetRelativeToggle(false);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, false);
  Peer::Dispatch(input, VK_LMENU, 0x38, false, 0, true, true);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, false);

  // Capture ends, and the key comes up elsewhere: it is forgotten.
  Peer::DownBeforeCapture(input, VK_LCONTROL);
  input.Capture(nullptr, false); // No installed hook: state-only reset.
  Peer::windows[VK_LCONTROL] = false;
  events.clear();
  Check(Peer::Dispatch(input, 'V', 0x2f, true) && events.size() == 1, "A key down before capture outlived it");
  Check(Peer::Dispatch(input, VK_LCONTROL, 0x1d, false), "A release after capture ended was passed on");
}

// The window thread was busy: keys wait in order, and nothing is lost or doubled.
void KeysThatWait() {
  std::vector<Event> events;
  RemoteInput* current = nullptr;
  bool endOnX = false;
  RemoteInput input([&](auto event) {
    events.push_back(std::move(event));
    const auto& type = std::get<std::string>(events.back().at(V("type")));
    if (endOnX && type == "input" && Number(events.back(), "vk") == 'X') { endOnX = false; current->Capture(nullptr, false); }
  });
  current = &input;
  const auto type = [&](size_t index) { return std::get<std::string>(events.at(index).at(V("type"))); };
  Peer::Begin(input);
  Check(Peer::Late(input, VK_LSHIFT, 0x2a, true) && Peer::Late(input, 'A', 0x1e, true) && Peer::Late(input, 'A', 0x1e, false) &&
        Peer::Late(input, VK_LSHIFT, 0x2a, false), "A waiting key was given to Windows");
  Check(events.empty(), "The hook's thread called back");
  Peer::Deliver(input);
  Check(events.size() == 4, "A waiting key was lost");
  WireKey(events[0], VK_LSHIFT, 0x2a, true, false);
  WireKey(events[1], 'A', 0x1e, true, false);
  WireKey(events[2], 'A', 0x1e, false, false);
  WireKey(events[3], VK_LSHIFT, 0x2a, false, false);

  // A key held during the pause repeats only while its press has been told.
  events.clear();
  for (int i = 0; i < 40; ++i) Check(Peer::Late(input, VK_BACK, 0x0e, true), "A repeat was given to Windows");
  Peer::Deliver(input);
  Check(events.size() == 1 && Down(events[0]), "The repeats of a pause came down at once");
  Peer::Dispatch(input, VK_BACK, 0x0e, true);
  Check(events.size() == 2 && Down(events[1]), "A held key stopped repeating after the pause");
  for (int i = 0; i < 3; ++i) Peer::Late(input, VK_BACK, 0x0e, true);
  Peer::Late(input, VK_BACK, 0x0e, false);
  Peer::Late(input, VK_BACK, 0x0e, true);
  Peer::Late(input, VK_BACK, 0x0e, false);
  Peer::Deliver(input);
  Check(events.size() == 6 && Down(events[2]) && !Down(events[3]) && Down(events[4]) && !Down(events[5]),
        "A second press during a pause was lost");

  // Five seconds without an answer: from then on Windows gets the keys, except
  // the release of one that the desktop has down.
  events.clear();
  Check(Peer::LateAt(input, 1000, 'A', 0x1e, true) && Peer::LateAt(input, 1100, 'A', 0x1e, false) &&
        Peer::LateAt(input, 5999, 'B', 0x30, true), "A key was given up too early");
  Check(!Peer::LateAt(input, 6000, VK_LMENU, 0x38, true) && !Peer::LateAt(input, 6100, VK_TAB, 0x0f, true) &&
        !Peer::LateAt(input, 6200, VK_TAB, 0x0f, false) && !Peer::LateAt(input, 6300, VK_LMENU, 0x38, false),
        "A window that does not answer kept Alt+Tab");
  Check(Peer::LateAt(input, 6400, 'B', 0x30, false), "A release for the desktop went to Windows");
  Check(!Peer::LateAt(input, 6500, VK_LSHIFT, 0x2a, true), "A window that does not answer kept Shift");
  Peer::Deliver(input);
  Check(events.size() == 4 && Number(events[0], "vk") == 'A' && Number(events[2], "vk") == 'B' && Down(events[2]) && !Down(events[3]),
        "What was typed before the limit was not told");
  // It answers again with Shift still down: the desktop hears of Shift with the next key.
  Check(Peer::LateAt(input, 6600, 'C', 0x2e, true) && Peer::LateAt(input, 6700, 'C', 0x2e, false) &&
        !Peer::LateAt(input, 6800, VK_LSHIFT, 0x2a, false), "The keyboard did not come back");
  Peer::Deliver(input);
  Check(events.size() == 8 && Number(events[4], "vk") == VK_LSHIFT && Down(events[4]) && Number(events[5], "vk") == 'C' &&
        Number(events[7], "vk") == VK_LSHIFT && !Down(events[7]), "Shift held over a pause was lost");

  // Another window came to the front: what was typed here is told, then the end.
  events.clear();
  Peer::Late(input, 'B', 0x30, true);
  KBDLLHOOKSTRUCT elsewhere{};
  elsewhere.vkCode = 'C';
  elsewhere.scanCode = 0x2e;
  Check(!Peer::Take(input, WM_KEYDOWN, elsewhere, false), "Another window's key was taken");
  Check(!input.captured(), "The end of a capture waited for the window thread");
  Peer::Deliver(input);
  Check(events.size() == 3 && type(0) == "input" && type(1) == "input.reset" && type(2) == "capture.released",
        "The end of a capture did not follow its keys");
  Check(Left(events[2]), "A window behind another did not say why its capture ended");
  input.Capture(nullptr, false);
  Check(events.size() == 3, "The end of a capture was told twice");

  // The window thread ends it: what waits is told first as well.
  events.clear();
  Peer::Begin(input);
  Peer::Late(input, 'D', 0x20, true);
  input.Capture(nullptr, false);
  Check(events.size() == 3 && type(0) == "input" && type(1) == "input.reset" && type(2) == "capture.released",
        "A key typed before the capture ended was lost");
  Check(!Left(events[2]), "A keyboard given back was told as a window left");
  events.clear();
  Peer::Begin(input);
  input.Leave();
  Check(events.size() == 2 && Left(events[1]) && !input.captured(), "The window that was left did not say so");
  events.clear();
  Peer::Begin(input);
  Peer::Late(input, VK_LCONTROL, 0x1d, true);
  Peer::Late(input, VK_LMENU, 0x38, true);
  Peer::Late(input, VK_LSHIFT, 0x2a, true);
  Peer::Late(input, VK_F12, 0x58, true);
  Peer::Deliver(input);
  Check(!input.captured() && type(events.size() - 1) == "capture.released" && !Left(events.back()),
        "The release key was told as a window left");

  // Ended by what a key led to: the keys after it are nobody's, the end is told once.
  events.clear();
  Peer::Begin(input);
  endOnX = true;
  for (const UINT vk : {UINT('W'), UINT('X'), UINT('Y')}) { Peer::Late(input, vk, 0x11, true); Peer::Late(input, vk, 0x11, false); }
  Peer::Deliver(input);
  Check(events.size() == 5 && Number(events[2], "vk") == 'X' && type(3) == "input.reset" && type(4) == "capture.released",
        "Keys outlived the capture that one of them ended");
  // Ended by the hook's thread and by a key of the same batch: still told once.
  events.clear();
  Peer::Begin(input);
  endOnX = true;
  Peer::Late(input, 'X', 0x2d, true);
  Peer::Take(input, WM_KEYDOWN, elsewhere, false);
  Peer::Deliver(input);
  Check(events.size() == 3 && type(1) == "input.reset" && type(2) == "capture.released", "An end was lost or told twice");
  Check(!input.captured(), "Memory test acquired an OS hook");
}

// come-back-keys-v1: a window in front again, before anything was meant for it.
void KeysAfterComingBack() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  struct Alt { UINT vk; DWORD flags; };
  for (const auto& alt : {Alt{VK_LMENU, 0}, Alt{VK_RMENU, LLKHF_EXTENDED}}) {
    const auto key = [&](bool down) { return Peer::Dispatch(input, alt.vk, 0x38, down, alt.flags, true, true); };
    const auto tab = [&](bool down) { return Peer::Dispatch(input, VK_TAB, 0x0f, down, 0, true, true); };
    // Alt+Tab, twice, with the Alt repeating, a Shift for the way back and an
    // arrow in Windows' own list: all of it Windows'.
    Peer::ComeBack(input);
    events.clear();
    for (int i = 0; i < 2; ++i) {
      Check(!key(true) && !key(true) && !tab(true) && !tab(false) && !Peer::Dispatch(input, VK_LSHIFT, 0x2a, true) &&
            !tab(true) && !tab(false) && !Peer::Dispatch(input, VK_LSHIFT, 0x2a, false) &&
            !Peer::Dispatch(input, VK_LEFT, 0x4b, true, LLKHF_EXTENDED) && !Peer::Dispatch(input, VK_LEFT, 0x4b, false, LLKHF_EXTENDED) &&
            !key(false), "Alt+Tab did not lead away again");
      Check(events.empty() && input.captured(), "The desktop heard of an Alt+Tab that led away");
    }
    // A key for the desktop: from here on Alt+Tab is the desktop's too.
    Check(Peer::Dispatch(input, 'A', 0x1e, true) && Peer::Dispatch(input, 'A', 0x1e, false) && events.size() == 2,
          "The first key did not reach the desktop");
    Check(key(true) && tab(true) && tab(false) && key(false) && events.size() == 6, "Alt+Tab after a key was not the desktop's");
    input.Capture(nullptr, false);

    // Alt by itself opens a menu there: its press is told with its release.
    Peer::ComeBack(input);
    events.clear();
    Check(!key(true) && events.empty(), "Alt alone was told before it was clear what it is for");
    Check(!key(false) && events.size() == 2, "Alt alone did not reach the desktop");
    WireKey(events[0], alt.vk, 0x38, true, alt.flags != 0);
    WireKey(events[1], alt.vk, 0x38, false, alt.flags != 0);
    Check(!Peer::Held(input, alt.vk) && key(true) && tab(true) && tab(false) && key(false), "Alt alone did not count as a key for the desktop");
    input.Capture(nullptr, false);

    // Alt+F: the desktop hears Alt first, and Windows gets the release it waits for.
    Peer::ComeBack(input);
    events.clear();
    Check(!key(true) && Peer::Dispatch(input, 'F', 0x21, true, 0, true, true) && events.size() == 2, "Alt+F did not reach the desktop");
    WireKey(events[0], alt.vk, 0x38, true, alt.flags != 0);
    WireKey(events[1], 'F', 0x21, true, false);
    Check(Peer::Dispatch(input, 'F', 0x21, false, 0, true, true) && !key(false) && events.size() == 4 && !Peer::Held(input, alt.vk),
          "Alt+F left Alt down");
    input.Capture(nullptr, false);

    // The Alt that led here, or closed the window before this one, is still
    // down: what is pressed with it stays Windows'.
    multitap::KeysDown down{};
    down[alt.vk] = true;
    Peer::ComeBack(input, down);
    events.clear();
    for (const auto [vk, scan] : {std::pair<UINT, UINT>{VK_ESCAPE, 0x01}, std::pair<UINT, UINT>{VK_F4, 0x3e}})
      Check(!Peer::Dispatch(input, vk, scan, true, 0, true, true) && !Peer::Dispatch(input, vk, scan, false, 0, true, true),
            "A key with the Alt that led here went to the desktop");
    Check(!key(false) && events.empty(), "The desktop heard of the Alt that led here");
    Check(Peer::Dispatch(input, 'A', 0x1e, true) && events.size() == 1, "The first key after it did not reach the desktop");
    Peer::Dispatch(input, 'A', 0x1e, false);
    input.Capture(nullptr, false);

    // A click into the picture, or a claim made by one: Alt+Tab is the desktop's.
    for (const bool click : {true, false}) {
      Peer::ComeBack(input);
      if (click) input.Used();
      else Check(input.Capture(nullptr, true), "A captured window did not stay so");
      events.clear();
      Check(key(true) && tab(true) && tab(false) && key(false) && events.size() == 4, "Alt+Tab after a click was not the desktop's");
      input.Capture(nullptr, false);
    }

    // Not a window that came back: as before.
    Peer::Begin(input);
    events.clear();
    Check(key(true) && tab(true) && tab(false) && key(false) && events.size() == 4, "Alt+Tab in a clicked window was kept from the desktop");
    input.Capture(nullptr, false);
  }
  // The Korean key in Right Alt's place is no Alt.
  Peer::ComeBack(input);
  events.clear();
  Check(Peer::Dispatch(input, VK_HANGUL, 0x38, true, LLKHF_EXTENDED, true, true) && events.size() == 1, "The Korean key was taken for Alt");
  Peer::Dispatch(input, VK_HANGUL, 0x38, false, LLKHF_EXTENDED, true, true);
  Check(Peer::Dispatch(input, VK_LMENU, 0x38, true, 0, true, true), "The Korean key did not count as a key for the desktop");
  input.Capture(nullptr, false);
  // Committed text counts as well.
  Peer::ComeBack(input);
  input.SetTextInputEnabled(true);
  Peer::Dispatch(input, VK_PACKET, 0xac00, true);
  Check(Peer::Dispatch(input, VK_LMENU, 0x38, true, 0, true, true), "Text did not count as a key for the desktop");
  input.Capture(nullptr, false);
  // The shortcut to the next desktop, with Alt pressed first.
  while (true) {
    MSG message{};
    if (!PeekMessageW(&message, reinterpret_cast<HWND>(-1), multitap::kNextDesktopMessage, multitap::kNextDesktopMessage, PM_REMOVE)) break;
  }
  Peer::ComeBack(input);
  Peer::Dispatch(input, VK_LMENU, 0x38, true, 0, true, true);
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, true);
  Check(Peer::Dispatch(input, VK_TAB, 0x0f, true) && !input.captured(), "The shortcut did not work in a window that came back");
  MSG message{};
  Check(PeekMessageW(&message, reinterpret_cast<HWND>(-1), multitap::kNextDesktopMessage, multitap::kNextDesktopMessage, PM_REMOVE) != FALSE,
        "The shortcut was not told");
}

multitap::KeysDown Keys(std::initializer_list<int> down) {
  multitap::KeysDown keys{};
  for (const int vk : down) keys[static_cast<size_t>(vk)] = true;
  return keys;
}
// The shortcut is posted to the window; without one it waits in this thread's queue.
int Switches() {
  MSG message{};
  int count = 0;
  while (PeekMessageW(&message, reinterpret_cast<HWND>(-1), multitap::kNextDesktopMessage, multitap::kNextDesktopMessage, PM_REMOVE)) ++count;
  return count;
}

void NextDesktopKeys() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  const auto type = [&](size_t i) { return std::get<std::string>(events.at(i).at(V("type"))); };
  struct Modifier { UINT vk, scan; };
  constexpr Modifier left[]{{VK_LCONTROL, 0x1d}, {VK_LMENU, 0x38}, {VK_LSHIFT, 0x2a}};
  constexpr Modifier right[]{{VK_RSHIFT, 0x36}, {VK_RCONTROL, 0x1d}, {VK_RMENU, 0x38}};
  Switches();
  // Either side, in any order.
  for (const auto& hand : {left, right}) {
    events.clear();
    Peer::Begin(input);
    for (size_t i = 0; i < 3; ++i) Check(Peer::Dispatch(input, hand[i].vk, hand[i].scan, true), "A modifier was not captured");
    Check(events.size() == 3 && Switches() == 0, "The modifiers alone did something");
    Check(Peer::Dispatch(input, VK_TAB, 0x0f, true, 0, true, true), "The shortcut's Tab reached Windows");
    Check(Switches() == 1, "Ctrl+Alt+Shift+Tab did not go to the next desktop once");
    // The desktop left behind gets its modifiers up and never sees the Tab.
    Check(events.size() == 5 && type(3) == "input.reset" && type(4) == "capture.released", "The desktop left behind kept its keys down");
    Check(!input.captured(), "The window left behind kept the keyboard");
  }
  // One of the three missing: Tab is the desktop's.
  for (size_t missing = 0; missing < 3; ++missing) {
    events.clear();
    Peer::Begin(input);
    for (size_t i = 0; i < 3; ++i) if (i != missing) Peer::Dispatch(input, left[i].vk, left[i].scan, true);
    Check(Peer::Dispatch(input, VK_TAB, 0x0f, true) && events.size() == 3, "Tab with two modifiers did not reach the desktop");
    WireKey(events[2], VK_TAB, 0x0f, true, false);
    // The third one now, Tab repeating: the Tab was the desktop's and stays so.
    Peer::Dispatch(input, left[missing].vk, left[missing].scan, true);
    Peer::Dispatch(input, VK_TAB, 0x0f, true);
    Check(events.size() == 5 && Switches() == 0 && input.captured(), "A Tab the desktop had down became the shortcut");
    input.Capture(nullptr, false);
  }
  // Ctrl was down before the capture: it counts.
  Peer::Begin(input, Keys({VK_LCONTROL}));
  Peer::Dispatch(input, VK_LMENU, 0x38, true);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, true);
  Peer::Dispatch(input, VK_TAB, 0x0f, true);
  Check(Switches() == 1 && !input.captured(), "Ctrl from before the capture did not count");

  // The next desktop, the four keys still down and Windows knowing of none.
  const auto all = Keys({VK_LCONTROL, VK_LMENU, VK_LSHIFT, VK_TAB});
  events.clear();
  Peer::Begin(input, {}, all);
  Check(Peer::Dispatch(input, VK_TAB, 0x0f, true) && events.empty() && Switches() == 0, "The repeating Tab went on by itself");
  for (const auto& [vk, scan] : {Modifier{VK_TAB, 0x0f}, left[1], left[2], left[0]})
    Check(Peer::Dispatch(input, vk, scan, false), "A release reached Windows without its press");
  Check(events.empty(), "The next desktop heard of the shortcut");
  // Afterwards they are ordinary keys.
  Check(Peer::Dispatch(input, VK_LCONTROL, 0x1d, true) && Peer::Dispatch(input, 'C', 0x2e, true) && events.size() == 2,
        "A key after the shortcut was not ordinary");
  WireKey(events[0], VK_LCONTROL, 0x1d, true, false);
  input.Capture(nullptr, false);

  // Tab again with the others still down: on to the window after it.
  events.clear();
  Peer::Begin(input, {}, all);
  Peer::Dispatch(input, VK_TAB, 0x0f, false);
  Check(Peer::Dispatch(input, VK_TAB, 0x0f, true) && Switches() == 1 && !input.captured(), "A second Tab did not go on");
  Check(events.size() == 2 && type(0) == "input.reset" && type(1) == "capture.released", "The window passed by was told keys");

  // Ctrl kept down for a copy there: the desktop hears Ctrl first, and its
  // release goes to the desktop but not to Windows.
  events.clear();
  Peer::Begin(input, {}, Keys({VK_LCONTROL}));
  Check(Peer::Dispatch(input, 'C', 0x2e, true) && events.size() == 2, "Ctrl carried over was not told before C");
  WireKey(events[0], VK_LCONTROL, 0x1d, true, false);
  Check(Peer::Dispatch(input, 'C', 0x2e, false), "C was not captured");
  Check(Peer::Dispatch(input, VK_LCONTROL, 0x1d, false), "A carried release reached Windows");
  WireKey(events.back(), VK_LCONTROL, 0x1d, false, false);
  Check(!Peer::Held(input, VK_LCONTROL), "Ctrl stayed down on the next desktop");
  input.Capture(nullptr, false);
  // One that Windows does have down is released there too.
  Peer::Begin(input, Keys({VK_LCONTROL}));
  Check(!Peer::Dispatch(input, VK_LCONTROL, 0x1d, false), "Windows kept Ctrl down");
  input.Capture(nullptr, false);
}

// A key on its way as the capture began: Windows counted it only afterwards.
void KeysOnTheirWay() {
  std::vector<Event> events;
  RemoteInput input([&](auto event) { events.push_back(std::move(event)); });
  struct Side { UINT vk, scan; bool extended; };
  constexpr Side sides[]{{VK_LSHIFT, 0x2a, false}, {VK_RSHIFT, 0x36, false}, {VK_LCONTROL, 0x1d, false},
                         {VK_RCONTROL, 0x1d, true}, {VK_LMENU, 0x38, false}, {VK_RMENU, 0x38, true}};
  const auto mark = [](const Side& side) { return side.extended ? DWORD(LLKHF_EXTENDED) : DWORD(0); };
  for (const bool came_back : {false, true}) for (const auto& side : sides) {
    const bool alt = side.vk == VK_LMENU || side.vk == VK_RMENU;
    const auto begin = [&](bool stale) {
      input.Capture(nullptr, false);
      events.clear();
      const auto down = stale ? Keys({static_cast<int>(side.vk)}) : multitap::KeysDown{};
      came_back ? Peer::ComeBack(input, down) : Peer::Begin(input, down);
      Peer::windows[side.vk] = !stale;
    };
    // Let go of: it still read as down, and no release of it comes any more.
    begin(true);
    Check(Peer::Dispatch(input, 'A', 0x1e, true) && Peer::Dispatch(input, 'A', 0x1e, false) && events.size() == 2 && !Peer::Held(input, side.vk),
          "A key let go of as the capture began went down on the desktop");
    WireKey(events[0], 'A', 0x1e, true, false);
    // Pressed anew it is an ordinary key; Alt in a window that came back is Windows' first.
    begin(true);
    const bool first = came_back && alt;
    Check(Peer::Dispatch(input, side.vk, side.scan, true, mark(side)) != first && events.size() == (first ? 0u : 1u), "Its next press was taken for a repeat");
    Peer::Dispatch(input, 'F', 0x21, true);
    Check(events.size() == 2 && Number(events[0], "vk") == static_cast<int>(side.vk) && Number(events[1], "vk") == 'F', "Its next press did not go with the key after it");
    Peer::Dispatch(input, 'F', 0x21, false);
    Check(Peer::Dispatch(input, side.vk, side.scan, false, mark(side)) != first && events.size() == 4 && !Peer::Held(input, side.vk) && !Peer::windows[side.vk],
          "Its next release was lost on one of the two sides");
    // Pressed: it read as up. The desktop hears of it with the next key, and both of its release.
    begin(false);
    Check(Peer::Dispatch(input, 'V', 0x2f, true) && events.size() == 2, "A key pressed as the capture began did not count for the next one");
    WireKey(events[0], side.vk, side.scan, true, side.extended);
    Peer::Dispatch(input, 'V', 0x2f, false);
    Check(!Peer::Dispatch(input, side.vk, side.scan, false, mark(side)) && events.size() == 4 && !Peer::Held(input, side.vk) && !Peer::windows[side.vk],
          "A key pressed as the capture began stayed down");
    // Alone it stays Windows'; only Alt in a window that came back is told, as a press and a release.
    begin(false);
    Check(!Peer::Dispatch(input, side.vk, side.scan, false, mark(side)) && !Peer::windows[side.vk] && !Peer::Held(input, side.vk), "Its release was kept from Windows");
    Check(events.size() == (first ? 2u : 1u) && !Down(events.back()), "Alone it went down on the desktop");
    // Told to the desktop, then let go of unseen: the next key brings its release.
    begin(false);
    Peer::Dispatch(input, 'V', 0x2f, true);
    Peer::Dispatch(input, 'V', 0x2f, false);
    Peer::windows[side.vk] = false;
    Check(Peer::Dispatch(input, 'X', 0x2d, true) && events.size() == 5 && !Peer::Held(input, side.vk), "A release that nobody saw left the key down");
    WireKey(events[3], side.vk, side.scan, false, side.extended);
    WireKey(events[4], 'X', 0x2d, true, false);
    Peer::Dispatch(input, 'X', 0x2d, false);
    // Pressed here, it is this capture's alone, whatever Windows says.
    begin(true);
    Peer::Dispatch(input, 'X', 0x2d, true);
    Peer::Dispatch(input, 'X', 0x2d, false);
    events.clear();
    Check(Peer::Dispatch(input, side.vk, side.scan, true, mark(side)) && Peer::Dispatch(input, 'C', 0x2e, true) && events.size() == 2 && Peer::Held(input, side.vk),
          "A key pressed here was let go of because Windows does not have it");
    Peer::Dispatch(input, 'C', 0x2e, false);
    Peer::Dispatch(input, side.vk, side.scan, false, mark(side));
  }
  // Alt pressed as a window came back: Alt+Tab leads away with it.
  Peer::ComeBack(input);
  Peer::windows[VK_LMENU] = true;
  events.clear();
  Check(!Peer::Dispatch(input, VK_TAB, 0x0f, true, 0, true, true) && !Peer::Dispatch(input, VK_TAB, 0x0f, false, 0, true, true) &&
        !Peer::Dispatch(input, VK_LMENU, 0x38, false, 0, true, true) && events.empty(), "Alt+Tab with an Alt on its way went to the desktop");
  // Another key than those: Windows had its press, so it gets the release.
  input.Capture(nullptr, false);
  Peer::Begin(input);
  Peer::windows['A'] = true;
  Check(!Peer::Dispatch(input, 'A', 0x1e, false) && !Peer::windows['A'], "A letter pressed as the capture began stayed down for Windows");
  // An Alt that is up is no part of the shortcut.
  input.Capture(nullptr, false);
  Switches();
  Peer::Begin(input, Keys({VK_LMENU}));
  Peer::windows[VK_LMENU] = false;
  Peer::Dispatch(input, VK_LCONTROL, 0x1d, true);
  Peer::Dispatch(input, VK_LSHIFT, 0x2a, true);
  Check(Peer::Dispatch(input, VK_TAB, 0x0f, true) && Switches() == 0 && input.captured(), "Ctrl+Shift+Tab went to the next desktop");
  // What a program of lower rights does to Windows' keys is not told.
  input.Capture(nullptr, false);
  Peer::Begin(input);
  events.clear();
  Check(!Peer::Dispatch(input, VK_LCONTROL, 0x1d, true, LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED) && Peer::windows[VK_LCONTROL], "A key of a program with lower rights was taken");
  Check(Peer::Dispatch(input, 'V', 0x2f, true) && events.size() == 1, "A key of a program with lower rights was told to the desktop");
  input.Capture(nullptr, false);
}

void KeysBetweenWindows() {
  using multitap::CarriedKeys;
  using Take = CarriedKeys::Take;
  const HWND window = reinterpret_cast<HWND>(uintptr_t(0x1234));
  const auto all = Keys({VK_LCONTROL, VK_LMENU, VK_LSHIFT, VK_TAB});
  const multitap::KeysDown none{};
  CarriedKeys keys;
  Check(!keys.any() && keys.Key(VK_TAB, true, all, 5) == Take::kPass, "Keys were kept without the shortcut");
  // Released before the next window has the keyboard: they go nowhere, then it is over.
  keys.Begin(all, window, 1000);
  Check(keys.active(1000) && keys.window() == window, "The shortcut's keys were not kept");
  Check(keys.Key(VK_TAB, true, none, 1030) == Take::kKeep, "A repeat was not kept");
  for (const UINT vk : {VK_TAB, VK_LSHIFT, VK_LMENU}) Check(keys.Key(vk, false, none, 1100) == Take::kKeep && keys.any(), "A release was not kept");
  Check(keys.Key('X', true, none, 1100) == Take::kPass && keys.Key('X', false, none, 1110) == Take::kPass, "Another key was kept");
  Check(keys.Key(VK_LCONTROL, false, none, 1200) == Take::kKeep && !keys.any(), "It did not end with the last release");
  // Tab a second time before the next window has it.
  keys.Begin(all, window, 1000);
  keys.Key(VK_TAB, false, none, 1050);
  Check(keys.Key(VK_TAB, true, none, 1100) == Take::kSwitch, "A second Tab was lost between the windows");
  Check(keys.TakeDown(1150) == all && !keys.any(), "The next window was not told what is down");
  // Only two of the three left: that Tab is an ordinary one.
  keys.Begin(all, window, 1000);
  keys.Key(VK_TAB, false, none, 1050); keys.Key(VK_LSHIFT, false, none, 1050);
  Check(keys.Key(VK_TAB, true, none, 1100) == Take::kPass, "Tab with two modifiers was the shortcut");
  Check(keys.TakeDown(1100) == Keys({VK_LCONTROL, VK_LMENU}), "A released key was still down");
  // Ctrl went down before the first window's capture: Windows has it.
  keys.Begin(Keys({VK_LMENU, VK_LSHIFT}), window, 1000);
  Check(keys.Key(VK_TAB, true, Keys({VK_LCONTROL}), 1100) == Take::kSwitch, "What Windows has down did not count");
  Check(keys.Key(VK_LCONTROL, false, none, 1150) == Take::kPass, "Windows was not told of its own key");
  // Nothing for three seconds: nothing is assumed any more. The clock may wrap.
  keys.Begin(all, window, DWORD(0) - 100);
  Check(keys.active(CarriedKeys::kLongest - 101) && !keys.active(CarriedKeys::kLongest - 100), "The time limit is wrong over the clock's wrap");
  Check(keys.Key(VK_LCONTROL, false, none, CarriedKeys::kLongest) == Take::kPass && !keys.any(), "An old press was still believed");
  keys.Begin(all, window, 1000);
  Check(keys.TakeDown(1000 + CarriedKeys::kLongest) == none, "Old presses were handed on");
}

void NextInOrder() {
  std::vector<bool> usable{true, true, true};
  const auto next = [&](size_t from) { return multitap::NextWindow(usable.size(), from, [&](size_t i) { return bool(usable[i]); }); };
  Check(next(0) == 1 && next(1) == 2 && next(2) == 0, "The windows do not follow round");
  usable[1] = false;
  Check(next(0) == 2 && next(2) == 0 && next(1) == 2, "A closing window was not passed by");
  usable[2] = false;
  Check(next(0) == 0, "The only window has another after it");
  usable = {true};
  Check(next(0) == 0, "One window alone has another after it");
}

int main() {
  try {
    for (const auto test : {DedicatedLanguageKeys, KeysTheLayoutMarks, ExistingKeysAndGuards, RelativeToggle, RelativeToggleQueueOwnership,
                            ReentrantCaptureReturn, KeysDownBeforeCapture, KeysThatWait, KeysAfterComingBack, NextDesktopKeys, KeysOnTheirWay,
                            KeysBetweenWindows, NextInOrder}) {
      Peer::StandInForWindows();
      test();
    }
    std::cout << "{\"kind\":\"substituted-keyboard-dispatch\",\"checks\":" << checks
              << ",\"osHookInstalled\":false,\"osInputInjected\":false,"
                 "\"physicalKeyboardVerified\":false,\"guestImeVerified\":false}\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
