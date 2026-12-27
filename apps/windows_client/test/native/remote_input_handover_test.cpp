// The keyboard going from one window to another while its keys are pressed and
// let go of: the product's hook and real key events, some thousand times.
//
// It presses Ctrl, Alt, Shift, Tab, Esc and F24 for the whole desktop, so only
// on a machine made for tests, and only when asked:
//   MULTITAP_THROWAWAY_MACHINE=yes  multitap_keyboard_handover_test live [rounds] [seed]
// Otherwise it presses nothing and says so.
#include "remote_input.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {
using V = flutter::EncodableValue;
using multitap::RemoteInput;
using Clock = std::chrono::steady_clock;

constexpr UINT kLead = WM_APP + 1;
constexpr int kKeys[] = {VK_LCONTROL, VK_LMENU, VK_LSHIFT, VK_TAB, VK_ESCAPE, VK_F24};

HWND list_window = nullptr, desktop_window = nullptr;
RemoteInput* input = nullptr;
bool came_back = false;
int lead_after = 0;                  // microseconds from the word to the window
Clock::time_point lead_at{};
bool lead_waits = false;
std::set<int> told;                  // down on the desktop, by what it was told
int told_f24 = 0, windows_f24 = 0;

void Told(flutter::EncodableMap event) {
  const auto type = std::get<std::string>(event.at(V("type")));
  if (type == "input.reset") told.clear();
  if (type != "input") return;
  const int vk = std::get<int32_t>(event.at(V("vk")));
  if (std::get<bool>(event.at(V("down")))) told.insert(vk);
  else told.erase(vk);
  if (vk == VK_F24) ++told_f24;
}
// The desktop's window comes to the front and takes the keyboard.
void Lead() {
  lead_waits = false;
  SetForegroundWindow(desktop_window);
  RemoteInput::WatchSwitchKeys(list_window, false);
  RemoteInput::WatchSwitchKeys(desktop_window, true);
  input->Capture(desktop_window, true, came_back);
}
LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case multitap::kNextDesktopMessage:
    case kLead:
      if (window == list_window) {
        lead_waits = true;
        lead_at = Clock::now() + std::chrono::microseconds(lead_after);
      }
      return 0;
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
      if (wparam == VK_F24) ++windows_f24;
      return 0;  // an Alt alone would open the window's own menu
    case WM_SYSCOMMAND:
      if ((wparam & 0xfff0) == SC_KEYMENU) return 0;
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
void Pump() {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
  if (lead_waits && Clock::now() >= lead_at) Lead();
}
template <class Done> bool Until(int milliseconds, const Done& done) {
  const auto end = Clock::now() + std::chrono::milliseconds(milliseconds);
  for (;;) {
    Pump();
    if (done()) return true;
    if (Clock::now() >= end) return false;
    if (!lead_waits) MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_ALLINPUT);
  }
}
void Wait(int microseconds) {
  if (microseconds >= 2000) { Sleep(DWORD(microseconds / 1000)); return; }
  for (const auto end = Clock::now() + std::chrono::microseconds(microseconds); Clock::now() < end;) YieldProcessor();
}
// As a keyboard gives it, scan code and all. [quietly]: past every capture.
void Key(int vk, bool down, bool quietly = false) {
  INPUT key{};
  key.type = INPUT_KEYBOARD;
  key.ki.wVk = WORD(vk);
  key.ki.wScan = WORD(MapVirtualKeyW(UINT(vk), MAPVK_VK_TO_VSC));
  key.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
  key.ki.dwExtraInfo = quietly ? 0x54425141 : 0;
  SendInput(1, &key, sizeof(INPUT));
}
std::string Name(int vk) {
  switch (vk) {
    case VK_LCONTROL: return "Ctrl";
    case VK_LMENU: return "Alt";
    case VK_LSHIFT: return "Shift";
    case VK_TAB: return "Tab";
    case VK_F24: return "F24";
    default: return std::to_string(vk);
  }
}

struct Step { int wait; int vk; bool down; };  // wait: microseconds; vk 0: the word to go to the desktop
}  // namespace

int wmain(int argc, wchar_t** argv) {
  wchar_t allowed[8]{};
  const bool made_for_tests = GetEnvironmentVariableW(L"MULTITAP_THROWAWAY_MACHINE", allowed, 8) && !wcscmp(allowed, L"yes");
  if (argc < 2 || wcscmp(argv[1], L"live") || !made_for_tests) {
    std::printf("keyboard handover: nothing was pressed (live, and MULTITAP_THROWAWAY_MACHINE=yes only on a machine made for tests)\n");
    return argc < 2 || wcscmp(argv[1], L"live") ? 0 : 2;
  }
  const int rounds = argc > 2 ? std::max(1, _wtoi(argv[2])) : 600;
  std::mt19937 dice(argc > 3 ? unsigned(_wtoi(argv[3])) : 1u);
  const auto roll = [&](int least, int most) { return std::uniform_int_distribution<int>(least, most)(dice); };

  WNDCLASSW kind{};
  kind.lpfnWndProc = Proc;
  kind.hInstance = GetModuleHandleW(nullptr);
  kind.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  kind.lpszClassName = L"MultitapKeyboardHandover";
  RegisterClassW(&kind);
  const auto window = [&](const wchar_t* name, int x) {
    return CreateWindowExW(WS_EX_TOPMOST, kind.lpszClassName, name, WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, 100, 420, 200, nullptr, nullptr, kind.hInstance, nullptr);
  };
  list_window = window(L"Keyboard handover: the list", 100);
  desktop_window = window(L"Keyboard handover: the desktop", 560);
  RemoteInput remote(Told);
  input = &remote;
  // A click brings the first window to the front whatever Windows thinks of this program.
  Until(300, [] { return false; });
  SetCursorPos(300, 240);
  INPUT click[2]{};
  click[0].type = click[1].type = INPUT_MOUSE;
  click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
  click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
  SendInput(2, click, sizeof(INPUT));
  if (!Until(3000, [] { return GetForegroundWindow() == list_window; })) { std::printf("the first window did not come to the front\n"); return 3; }

  struct Tally { int rounds = 0, desktop = 0, pc = 0, windows = 0, lost = 0, late = 0; std::map<std::string, int> which; };
  const char* const kinds[] = {"the shortcut", "Alt that led here", "a press on its way"};
  Tally tally[3];
  int shown = 0;
  const auto began = Clock::now();
  for (int round = 0; round < rounds * 3; ++round) {
    const int what = round % 3;
    Tally& here = tally[what];
    ++here.rounds;
    // Back to the list, nothing down anywhere.
    remote.Capture(nullptr, false);
    RemoteInput::WatchSwitchKeys(desktop_window, false);
    SetForegroundWindow(list_window);
    RemoteInput::WatchSwitchKeys(list_window, true);
    for (const int vk : kKeys) if (GetAsyncKeyState(vk) & 0x8000) Key(vk, false, true);
    if (!Until(2000, [] { return GetForegroundWindow() == list_window; })) { std::printf("the list did not come back\n"); return 3; }
    told.clear();
    told_f24 = windows_f24 = 0;
    lead_waits = false;

    std::vector<Step> steps;
    if (what == 0) {
      // Ctrl+Alt+Shift+Tab at the list; the window comes while the hand lets go.
      came_back = roll(0, 1) != 0;
      lead_after = roll(0, 1) ? roll(0, 12000) : roll(0, 1500);
      const int gap = roll(0, 1) ? 0 : 2500;
      for (const int vk : {VK_LCONTROL, VK_LMENU, VK_LSHIFT, VK_TAB}) steps.push_back({roll(0, 300), vk, true});
      std::vector<int> up{VK_LCONTROL, VK_LMENU, VK_LSHIFT, VK_TAB};
      std::shuffle(up.begin(), up.end(), dice);
      for (const int vk : up) steps.push_back({roll(0, 1000) + (gap ? roll(0, gap) : 0), vk, false});
    } else if (what == 1) {
      // Alt+Tab ends with the Alt let go of, and that brings the window.
      came_back = true;
      lead_after = roll(0, 400);
      steps.push_back({0, VK_LMENU, true});
      const int apart = roll(-300, 300);
      if (apart < 0) { steps.push_back({3000, 0, true}); steps.push_back({-apart, VK_LMENU, false}); }
      else { steps.push_back({3000, VK_LMENU, false}); steps.push_back({apart, 0, true}); }
    } else {
      // A modifier goes down as the window comes, and up a little later.
      came_back = roll(0, 1) != 0;
      lead_after = roll(0, 400);
      const int vk = roll(0, 1) ? VK_LCONTROL : VK_LSHIFT, apart = roll(-300, 300);
      if (apart < 0) { steps.push_back({3000, 0, true}); steps.push_back({-apart, vk, true}); }
      else { steps.push_back({3000, vk, true}); steps.push_back({apart, 0, true}); }
      steps.push_back({roll(3000, 12000), vk, false});
    }
    std::thread hand([steps] {
      for (const auto& step : steps) {
        Wait(step.wait);
        if (step.vk) Key(step.vk, step.down);
        else PostMessageW(list_window, kLead, 0, 0);
      }
    });
    bool over = false;
    std::thread watch([&] { hand.join(); over = true; PostMessageW(list_window, WM_NULL, 0, 0); });
    const bool there = Until(3000, [&] { return over && !lead_waits && remote.captured() && GetForegroundWindow() == desktop_window; });
    watch.join();
    if (!there) { ++here.late; continue; }
    // One key after it, as the hand would type.
    const int pause = roll(1, 6);
    Until(pause, [] { return false; });
    std::thread type([] { Key(VK_F24, true); Wait(3000); Key(VK_F24, false); });
    const bool heard = Until(1000, [] { return told_f24 + windows_f24 >= 2; });
    type.join();
    Until(2, [] { return false; });
    std::string row;
    if (!heard) ++here.lost;
    if (windows_f24) { ++here.windows; row += " typed into this PC's window;"; }
    for (const int vk : told) { row += " " + Name(vk) + " stayed down on the desktop;"; ++here.which["desktop " + Name(vk)]; }
    if (!told.empty()) ++here.desktop;
    bool kept = false;
    for (const int vk : kKeys) if (GetAsyncKeyState(vk) & 0x8000) { kept = true; row += " " + Name(vk) + " stayed down at the PC;"; ++here.which["PC " + Name(vk)]; }
    if (kept) ++here.pc;
    if (!row.empty() && ++shown <= 12) std::printf("round %d, %s:%s\n", round, kinds[what], row.c_str());
  }
  remote.Capture(nullptr, false);
  RemoteInput::WatchSwitchKeys(list_window, false);
  for (const int vk : kKeys) if (GetAsyncKeyState(vk) & 0x8000) Key(vk, false, true);
  int faults = 0;
  for (int i = 0; i < 3; ++i) {
    const Tally& t = tally[i];
    faults += t.desktop + t.pc + t.windows + t.lost + t.late;
    std::printf("%s: %d rounds, a key stayed down on the desktop %d, at the PC %d, typing went to the PC %d, a key was lost %d, no window %d;",
                kinds[i], t.rounds, t.desktop, t.pc, t.windows, t.lost, t.late);
    for (const auto& [name, count] : t.which) std::printf(" %s %d", name.c_str(), count);
    std::printf("\n");
  }
  std::printf("keyboard handover: %d rounds in %.0f s, %d faults\n", rounds * 3, std::chrono::duration<double>(Clock::now() - began).count(), faults);
  DestroyWindow(desktop_window);
  DestroyWindow(list_window);
  return faults ? 1 : 0;
}
