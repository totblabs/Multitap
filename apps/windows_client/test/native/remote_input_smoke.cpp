// Actual OS hook/focus checks plus explicitly simulated physical-key dispatch.
// Never inject global shortcuts: SendInput is limited to F24 in this QA window.
#include "remote_input.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace multitap {
struct RemoteInputTestPeer {
  static bool Installed(const RemoteInput& input) { return input.captured(); }
  static bool Dispatch(RemoteInput& input, UINT vk, UINT scan, bool down,
                       DWORD flags = 0, bool foreground = true, ULONG_PTR extra = 0) {
    KBDLLHOOKSTRUCT key{};
    key.vkCode = vk; key.scanCode = scan; key.flags = flags;
    key.dwExtraInfo = extra;
    bool taken = false;
    { RemoteInput::Lock lock; taken = input.HandleKey(down ? WM_KEYDOWN : WM_KEYUP, key, foreground); }
    input.Deliver(true);
    return taken;
  }
};
}
namespace {
using V = flutter::EncodableValue;
using multitap::RemoteInput;
using Peer = multitap::RemoteInputTestPeer;
RemoteInput* current = nullptr;
HWND peer_window = nullptr;
int received_f24 = 0, observed_injected = 0, deactivations = 0;
bool peer_mode = false;
std::string order;  // of the clicks and keys that reach the window thread
void Check(bool okay, const char* message) {
  if (!okay) throw std::runtime_error(message);
}
LRESULT CALLBACK Observe(int code, WPARAM message, LPARAM data) {
  if (code >= 0) {
    auto* key = reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
    if (key->vkCode == VK_F24 && (key->flags & LLKHF_INJECTED)) ++observed_injected;
  }
  return CallNextHookEx(nullptr, code, message, data);
}
LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_KEYDOWN || message == WM_KEYUP) {
    if (wparam == VK_F24) ++received_f24;
  }
  if (message == WM_INPUT) {
    RAWINPUT raw{}; UINT size = sizeof(raw);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != UINT(-1) &&
        raw.header.dwType == RIM_TYPEMOUSE && (raw.data.mouse.lLastX || raw.data.mouse.lLastY)) order += 'm';
  }
  if (message == WM_LBUTTONDOWN) order += 'd';
  if (message == WM_LBUTTONUP) order += 'u';
  if (message == WM_ACTIVATEAPP && !wparam && current) {
    ++deactivations;
    current->Capture(nullptr, false);  // Same dispatch as FlutterWindow.
  }
  if (message == WM_APP + 1) { peer_window = reinterpret_cast<HWND>(wparam); return 0; }
  if (message == WM_APP + 2 && peer_mode) { SetForegroundWindow(window); return 0; }
  if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
  if (message == WM_DESTROY) { if (peer_mode) PostQuitMessage(0); return 0; }
  return DefWindowProcW(window, message, wparam, lparam);
}
void Pump() {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&message); DispatchMessageW(&message);
  }
}
// Marked QA input passes every capture hook: F24 is never left down here.
void ReleaseF24() {
  INPUT up{}; up.type = INPUT_KEYBOARD; up.ki.wVk = VK_F24;
  up.ki.dwFlags = KEYEVENTF_KEYUP; up.ki.dwExtraInfo = 0x54425141;
  SendInput(1, &up, sizeof(INPUT));
  Pump();
}
template <class Predicate> bool Wait(Predicate predicate, int milliseconds = 2500) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
  do { Pump(); if (predicate()) return true; Sleep(5); } while (std::chrono::steady_clock::now() < until);
  return false;
}
HWND CreateQaWindow() {
  WNDCLASSW klass{}; klass.lpfnWndProc = WindowProc;
  klass.hInstance = GetModuleHandleW(nullptr); klass.lpszClassName = L"MultitapRemoteInputQA";
  klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  RegisterClassW(&klass);
  return CreateWindowW(klass.lpszClassName,
    peer_mode ? L"Multitap input QA - focus peer" : L"Multitap input QA - isolated keyboard check",
    WS_OVERLAPPEDWINDOW, 100, 100, 620, 180, nullptr, nullptr, klass.hInstance, nullptr);
}
std::string Type(const flutter::EncodableMap& event) {
  return std::get<std::string>(event.at(V("type")));
}
bool FieldBool(const flutter::EncodableMap& event, const char* field) {
  return std::get<bool>(event.at(V(field)));
}
int FieldInt(const flutter::EncodableMap& event, const char* field) {
  return std::get<int32_t>(event.at(V(field)));
}
}
// A real click of this PC's pointer, so only where nobody uses it.
void Click(HWND window, bool down) {
  RECT area{}; GetClientRect(window, &area);
  POINT middle{area.right / 2, area.bottom / 2}; ClientToScreen(window, &middle);
  if (down) { SetCursorPos(middle.x, middle.y); Sleep(20); }
  INPUT click{}; click.type = INPUT_MOUSE; click.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
  SendInput(1, &click, sizeof(INPUT));
}
int wmain(int argc, wchar_t** argv) {
  peer_mode = argc == 3 && std::wstring(argv[1]) == L"--peer";
  const bool click = argc == 2 && std::wstring(argv[1]) == L"--click";
  HWND window = CreateQaWindow();
  if (!window) return 2;
  if (peer_mode) {
    ShowWindow(window, SW_SHOWNOACTIVATE);
    const HWND parent = reinterpret_cast<HWND>(std::stoull(argv[2]));
    PostMessageW(parent, WM_APP + 1, reinterpret_cast<WPARAM>(window), 0);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message); DispatchMessageW(&message);
    }
    return 0;
  }
  PROCESS_INFORMATION child{};
  HHOOK observer = nullptr;
  try {
    // Windows lets a program started in the background take the foreground only while its lock has run out, and
    // on a PC where that lock never runs out (ForegroundLockTimeout at its largest, as on the development PC)
    // this window stayed behind whenever the taskbar or another program had been used last: the test then
    // failed without having sent anything (2026-12-24, 2026-12-25). Joined to the input of the thread that owns
    // the foreground window, this thread may move the foreground, as that thread itself may. Nothing is typed
    // or clicked for it.
    const HWND front = GetForegroundWindow();
    const DWORD front_thread = front ? GetWindowThreadProcessId(front, nullptr) : 0;
    const bool joined = front_thread && front_thread != GetCurrentThreadId() && AttachThreadInput(GetCurrentThreadId(), front_thread, TRUE);
    ShowWindow(window, SW_SHOW); SetForegroundWindow(window);
    if (joined) AttachThreadInput(GetCurrentThreadId(), front_thread, FALSE);
    // A panel of the shell in front (Search, Start) cannot be joined, and while it is open Windows gives the
    // foreground to nobody else: with the Search panel open the test failed twice (2026-12-25), and a hot key of
    // this window, tried then as a second way, arrived and did not bring the window forward either. Such a panel
    // goes away only by the person's own key or click, so the test still ends here, and it names the program
    // in front so that the reason can be read in the batch's one line.
    if (!Wait([&] { return GetForegroundWindow() == window; })) {
      DWORD foreground_pid = 0;
      GetWindowThreadProcessId(GetForegroundWindow(), &foreground_pid);
      std::cerr << "Foreground guard ownPid=" << GetCurrentProcessId()
                << " foregroundPid=" << foreground_pid << " hwnd=" << GetForegroundWindow()
                << " joined=" << joined << '\n';
      // The program in front, by its file name only (no window title: a title can hold a person's words).
      std::string reason = "QA window could not obtain foreground (in front: ";
      wchar_t path[MAX_PATH]{}; DWORD length = MAX_PATH;
      const HANDLE process = foreground_pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, foreground_pid) : nullptr;
      std::string name = "unknown";
      if (process) {
        if (QueryFullProcessImageNameW(process, 0, path, &length)) {
          const std::wstring whole(path, length); const size_t slash = whole.find_last_of(L'\\');
          name.clear(); for (const wchar_t c : whole.substr(slash == std::wstring::npos ? 0 : slash + 1)) name += c < 128 ? char(c) : '?';
        }
        CloseHandle(process);
      }
      reason += name + "); no input sent";
      Check(false, reason.c_str());
    }
    std::vector<flutter::EncodableMap> events;
    RemoteInput input([&](auto event) {
      if (Type(event) == "input") order += FieldBool(event, "down") ? 'K' : 'k';
      events.push_back(std::move(event));
    });
    current = &input;
    auto capture = [&] {
      Check(GetForegroundWindow() == window, "Refusing capture outside QA foreground");
      Check(input.Capture(window, true) && Peer::Installed(input), "WH_KEYBOARD_LL registration failed");
    };
    auto key = [&](UINT vk, UINT scan, bool down, DWORD flags = 0) {
      Check(Peer::Dispatch(input, vk, scan, down, flags), "Simulated ordinary key was not consumed");
    };
    capture();
    observer = SetWindowsHookExW(WH_KEYBOARD_LL, Observe, GetModuleHandleW(nullptr), 0);
    Check(observer != nullptr, "QA observation hook failed");
    Check(GetForegroundWindow() == window, "Refusing SendInput outside QA foreground");
    INPUT harmless[2]{};
    for (auto& item : harmless) { item.type = INPUT_KEYBOARD; item.ki.wVk = VK_F24; item.ki.dwExtraInfo = 0x54425141; }
    harmless[1].ki.dwFlags = KEYEVENTF_KEYUP;
    Check(SendInput(2, harmless, sizeof(INPUT)) == 2, "QA F24 SendInput failed");
    Check(Wait([&] { return received_f24 == 2 && observed_injected == 2; }), "Injected F24 did not reach own QA window");
    Check(events.empty(), "Injected F24 incorrectly re-entered remote stream");
    UnhookWindowsHookEx(observer); observer = nullptr;

    // F24 down in Windows when capture begins: its press went to Windows, so
    // its release must reach Windows too, or Windows keeps it down.
    input.Capture(nullptr, false);
    INPUT held{}; held.type = INPUT_KEYBOARD; held.ki.wVk = VK_F24; held.ki.dwExtraInfo = 0x54425141;
    const int before_held = received_f24;
    Check(GetForegroundWindow() == window, "Refusing SendInput outside QA foreground");
    Check(SendInput(1, &held, sizeof(INPUT)) == 1, "QA F24 press failed");
    Check(Wait([&] { return received_f24 == before_held + 1; }), "Held F24 did not reach own QA window");
    capture();
    held.ki.dwFlags = KEYEVENTF_KEYUP; held.ki.dwExtraInfo = 0;  // Through production dispatch.
    const size_t before_release = events.size();
    Check(SendInput(1, &held, sizeof(INPUT)) == 1, "QA F24 release failed");
    const bool reached = Wait([&] { return received_f24 == before_held + 2; }, 1000);
    const bool still_down = (GetAsyncKeyState(VK_F24) & 0x8000) != 0;
    ReleaseF24();
    Check(events.size() == before_release + 1 && !FieldBool(events.back(), "down") &&
          FieldInt(events.back(), "vk") == VK_F24, "Held F24 release was not sent to the remote");
    Check(reached && !still_down, "Held F24 release was kept from Windows (left down)");

    // This thread stands still for longer than Windows waits for a hook: the
    // keys made meanwhile reach the remote, all and in order, and not this window.
    const size_t before_hold = events.size();
    const int window_before_hold = received_f24;
    bool sent = true;
    DWORD slowest = 0;
    std::thread typist([&] {
      for (int i = 0; i < 10; ++i) {
        Sleep(80);
        INPUT f24{}; f24.type = INPUT_KEYBOARD; f24.ki.wVk = VK_F24;
        f24.ki.dwFlags = i % 2 ? KEYEVENTF_KEYUP : 0;
        const DWORD began = GetTickCount();
        sent = SendInput(1, &f24, sizeof(INPUT)) == 1 && sent;
        slowest = std::max(slowest, GetTickCount() - began);
      }
    });
    Sleep(1500);
    typist.join();
    Check(sent, "QA F24 during the hold failed");
    Check(events.size() == before_hold, "A key called back from another thread");
    const bool all = Wait([&] { return events.size() >= before_hold + 10; }, 1000);
    Pump();
    ReleaseF24();
    Check(received_f24 - window_before_hold <= 1, "Keys made while the window thread was busy went to the window");
    Check(all && events.size() == before_hold + 10, "Keys made while the window thread was busy were lost");
    for (int i = 0; i < 10; ++i) Check(FieldBool(events[before_hold + i], "down") == (i % 2 == 0), "Keys came out of order after a hold");
    Check(slowest < 200, "The keyboard waited for the busy window thread");
    const DWORD waited = input.TakeLongestWait();
    Check(waited >= 1000 && waited < 1600 && input.TakeLongestWait() == 0, "The longest wait of a key was told wrong");

    // A click, then keys, then a click, all while this thread stands still:
    // the remote is told in that order, or the text goes where the click was not yet.
    if (click) {
      Pump(); order.clear();
      std::thread hand([&] {
        const auto tap = [](bool down) {
          INPUT f24{}; f24.type = INPUT_KEYBOARD; f24.ki.wVk = VK_F24; f24.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
          SendInput(1, &f24, sizeof(INPUT)); Sleep(60);
        };
        Sleep(100); Click(window, true); Sleep(60); Click(window, false); Sleep(60);
        tap(true); tap(false); tap(true); tap(false);
        Click(window, true); Sleep(60); Click(window, false); Sleep(60);
        tap(true); tap(false);
      });
      Sleep(1500);
      hand.join();
      Wait([&] { return order.size() >= 10; }, 2000);
      ReleaseF24();
      std::cout << "order after a hold: " << order << '\n';
      Check(order == "duKkKkduKk", "Clicks and keys of a hold were told out of order");

      // The same when the key itself waits for a moment only.
      for (int round = 0; round < 3; ++round) {
        Pump(); order.clear();
        std::thread quick([&] {
          Sleep(60); Click(window, true); Sleep(40); Click(window, false); Sleep(40);
          INPUT f24{}; f24.type = INPUT_KEYBOARD; f24.ki.wVk = VK_F24;
          SendInput(1, &f24, sizeof(INPUT));
        });
        Sleep(200);
        quick.join();
        const DWORD before = GetTickCount();
        Wait([&] { return order.size() >= 3; }, 2000);
        ReleaseF24();
        Pump();
        std::cout << "order after a short hold: " << order << " (" << GetTickCount() - before << " ms)\n";
        Check(order.rfind("duK", 0) == 0, "A key that waited for a moment overtook the click before it");
      }

      // With the mouse locked its movement comes raw: aim, click, key.
      RAWINPUTDEVICE mouse{1, 2, 0, window};
      Check(RegisterRawInputDevices(&mouse, 1, sizeof(mouse)) != FALSE, "Raw mouse registration failed");
      Pump(); order.clear();
      std::thread aim([&] {
        Sleep(100);
        INPUT move{}; move.type = INPUT_MOUSE; move.mi.dwFlags = MOUSEEVENTF_MOVE; move.mi.dx = 5;
        SendInput(1, &move, sizeof(INPUT)); Sleep(60);
        INPUT press{}; press.type = INPUT_MOUSE; press.mi.dwFlags = MOUSEEVENTF_LEFTDOWN; SendInput(1, &press, sizeof(INPUT)); Sleep(60);
        press.mi.dwFlags = MOUSEEVENTF_LEFTUP; SendInput(1, &press, sizeof(INPUT)); Sleep(60);
        for (const DWORD flags : {DWORD(0), DWORD(KEYEVENTF_KEYUP)}) {
          INPUT f24{}; f24.type = INPUT_KEYBOARD; f24.ki.wVk = VK_F24; f24.ki.dwFlags = flags;
          SendInput(1, &f24, sizeof(INPUT)); Sleep(60);
        }
      });
      Sleep(900);
      aim.join();
      Wait([&] { return order.size() >= 5; }, 2000);
      ReleaseF24();
      mouse.dwFlags = RIDEV_REMOVE; mouse.hwndTarget = nullptr;
      RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
      std::cout << "order of aim, click and key: " << order << '\n';
      Check(order == "mduKk", "A click overtook the movement before it");
      input.TakeLongestWait();
    }

    // The following vectors call production dispatch, not an OS physical keyboard.
    for (auto vector : std::vector<std::pair<UINT, UINT>>{
      {VK_HANGUL, 0xF2}, {VK_HANJA, 0xF1}, {VK_HANGUL, 0x38},
      {VK_RMENU, 0x38}, {VK_LWIN, 0x5B}, {VK_RWIN, 0x5C}}) {
      key(vector.first, vector.second, true, LLKHF_EXTENDED);
      Check(FieldInt(events.back(), "vk") == static_cast<int>(vector.first) &&
            FieldInt(events.back(), "scan") == static_cast<int>(vector.second) &&
            FieldBool(events.back(), "extended") && FieldBool(events.back(), "down"), "VK/scan/extended changed");
      key(vector.first, vector.second, false, LLKHF_EXTENDED);
      Check(!FieldBool(events.back(), "down"), "Key release lost");
    }
    key(VK_LMENU, 0x38, true); key(VK_TAB, 0x0F, true);
    key(VK_TAB, 0x0F, false); key(VK_LMENU, 0x38, false);
    key(VK_LCONTROL, 0x1D, true); key(VK_RSHIFT, 0x36, true);
    key(VK_ESCAPE, 1, true); key(VK_ESCAPE, 1, false);
    key(VK_RSHIFT, 0x36, false); key(VK_LCONTROL, 0x1D, false);
    const size_t before_repeat = events.size();
    key('A', 0x1E, true); key('A', 0x1E, true); key('A', 0x1E, true); key('A', 0x1E, false);
    Check(events.size() == before_repeat + 4, "Auto-repeat suppressed");
    key(VK_LCONTROL, 0x1D, true); key(VK_RCONTROL, 0x1D, true, LLKHF_EXTENDED);
    key(VK_LCONTROL, 0x1D, false);  // Right Ctrl must remain held.
    key(VK_RMENU, 0x38, true, LLKHF_EXTENDED); key(VK_LSHIFT, 0x2A, true);
    Check(Peer::Dispatch(input, VK_F12, 0x58, true), "Release shortcut not consumed");
    Check(!Peer::Installed(input) && Type(events[events.size()-2]) == "input.reset" &&
          Type(events.back()) == "capture.released", "Tracked right-modifier release did not reset/unhook");
    const size_t released = events.size();
    input.Capture(nullptr, false);
    Check(events.size() == released, "Release not idempotent");
    capture();
    key(VK_F12, 0x58, true); key(VK_F12, 0x58, false);
    Check(Peer::Installed(input), "Modifier state leaked across capture");
    key(VK_LCONTROL, 0x1D, true); key(VK_LMENU, 0x38, true);
    Check(!Peer::Dispatch(input, VK_DELETE, 0x53, true, LLKHF_EXTENDED), "Secure attention Delete was consumed");
    Check(!Peer::Installed(input) && Type(events.back()) == "capture.released", "Secure attention did not release capture");
    capture();
    // A lone Ctrl+Alt is ordinary input (there is no mouse-confine release
    // chord), so it reaches the remote and keeps capture.
    key(VK_LCONTROL, 0x1D, true); key(VK_LMENU, 0x38, true);
    key(VK_LMENU, 0x38, false); key(VK_LCONTROL, 0x1D, false);
    Check(Peer::Installed(input) && !FieldBool(events.back(), "down"), "A lone Ctrl+Alt released input");
    Check(!Peer::Dispatch(input, 'A', 0x1E, true, LLKHF_INJECTED, true, 0x54425141), "Marked QA simulation was consumed");

    // A separate QA process creates an actual WM_ACTIVATEAPP(false) transition.
    wchar_t executable[MAX_PATH]{}; GetModuleFileNameW(nullptr, executable, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --peer " +
        std::to_wstring(reinterpret_cast<uintptr_t>(window));
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    Check(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child), "QA peer launch failed");
    Check(Wait([] { return peer_window != nullptr; }), "QA peer did not create its window");
    AllowSetForegroundWindow(child.dwProcessId);
    const size_t before_focus = events.size();
    PostMessageW(peer_window, WM_APP + 2, 0, 0);
    Check(Wait([&] { return GetForegroundWindow() == peer_window && !Peer::Installed(input); }), "Actual own-process focus loss did not release hook");
    Check(deactivations > 0 && events.size() == before_focus + 2 &&
          Type(events[before_focus]) == "input.reset" && Type(events.back()) == "capture.released", "Focus loss did not emit reset/release");
    Check(!input.Capture(window, true), "Background QA window acquired keyboard hook");

    // A key, then another program comes to the front, all while this thread
    // stands still: the key is told, then the end, once each.
    SetForegroundWindow(window);
    Check(Wait([&] { return GetForegroundWindow() == window; }), "QA window could not regain foreground");
    capture();
    const size_t before_switch = events.size();
    std::thread switcher([&] {
      Sleep(50);
      for (const DWORD flags : {DWORD(0), DWORD(KEYEVENTF_KEYUP)}) {
        INPUT f24{}; f24.type = INPUT_KEYBOARD; f24.ki.wVk = VK_F24; f24.ki.dwFlags = flags;
        SendInput(1, &f24, sizeof(INPUT)); Sleep(30);
      }
      AllowSetForegroundWindow(child.dwProcessId);
      PostMessageW(peer_window, WM_APP + 2, 0, 0);
    });
    Sleep(900);
    switcher.join();
    Check(events.size() == before_switch, "A key called back from another thread");
    Check(Wait([&] { return events.size() >= before_switch + 4; }, 1500), "A key or the end was lost when another program took the front");
    Pump();
    ReleaseF24();
    Check(GetForegroundWindow() == peer_window && events.size() == before_switch + 4 && !Peer::Installed(input) &&
          Type(events[before_switch]) == "input" && Type(events[before_switch + 1]) == "input" &&
          Type(events[before_switch + 2]) == "input.reset" && Type(events.back()) == "capture.released",
          "A key before another program took the front was told wrong");
    PostMessageW(peer_window, WM_CLOSE, 0, 0);
    Check(Wait([&] { return WaitForSingleObject(child.hProcess, 0) == WAIT_OBJECT_0; }), "QA peer did not exit");
    SetForegroundWindow(window);
    Check(Wait([&] { return GetForegroundWindow() == window; }), "QA window could not regain foreground");
    capture(); input.Capture(nullptr, false);
    current = nullptr;
    std::cout << "PASS actualHookRegistration=1 injectedF24PassThrough=2 actualOwnProcessFocusRelease=1 "
                 "idempotentUnhook=1 simulatedKoreanVkScan=3 simulatedWinAltTabCtrlShiftEsc=1 "
                 "simulatedRepeat=4 simulatedTrackedModifierRelease=1 simulatedLoneCtrlAltKept=1 "
                 "heldF24ReleaseToWindows=1 keysDuringHold=10 keysBeforeSwitch=2 "
                 "physicalKeysTested=0\n";
    CloseHandle(child.hThread); CloseHandle(child.hProcess);
    DestroyWindow(window); return 0;
  } catch (const std::exception& failure) {
    current = nullptr;
    if (observer) UnhookWindowsHookEx(observer);
    ReleaseF24();
    if (peer_window) PostMessageW(peer_window, WM_CLOSE, 0, 0);
    if (child.hThread) CloseHandle(child.hThread);
    if (child.hProcess) CloseHandle(child.hProcess);
    DestroyWindow(window);
    std::cerr << "FAIL " << failure.what() << '\n'; return 1;
  }
}
