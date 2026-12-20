// What Windows does with keys while the thread of a low-level keyboard hook stands still: whether the hook still gets
// them afterwards, whether the window does, and whether the hook is still there.
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
static DWORD began; static std::vector<std::string> rows; static HHOOK hook; static std::atomic<bool> swallow{true};
static void Note(const char* what, UINT vk, bool down, DWORD when) { char line[160]; std::snprintf(line, sizeof line, "    %5lu %s %c%s (made %lu)", GetTickCount() - began, what, int(vk), down ? "+" : "-", when - began); rows.push_back(line); }
static LRESULT CALLBACK Hook(int code, WPARAM message, LPARAM data) {
  const auto* key = reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
  if (code >= 0 && key->vkCode >= 'A' && key->vkCode <= 'Z') { Note("hook  ", key->vkCode, message == WM_KEYDOWN || message == WM_SYSKEYDOWN, key->time); if (swallow) return 1; }
  return CallNextHookEx(nullptr, code, message, data);
}
static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM w, LPARAM l) {
  if (message == WM_KEYDOWN || message == WM_KEYUP) if (w >= 'A' && w <= 'Z') Note("window", UINT(w), message == WM_KEYDOWN, GetMessageTime());
  if (message == WM_SYSCOMMAND && (w & 0xfff0) == SC_KEYMENU) return 0;  // the Alt below would open the menu and wait in it
  return DefWindowProcW(window, message, w, l);
}
static void Key(char vk, bool down) { INPUT i{}; i.type = INPUT_KEYBOARD; i.ki.wVk = WORD(vk); i.ki.wScan = WORD(MapVirtualKeyW(UINT(vk), MAPVK_VK_TO_VSC)); i.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP; SendInput(1, &i, sizeof i); }
static void Pump(DWORD ms) { const DWORD end = GetTickCount() + ms; MSG m; while (int(end - GetTickCount()) > 0) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT); } }
static void Case(const char* name, DWORD hold, const std::string& keys, DWORD gap) {
  rows.clear(); began = GetTickCount(); std::vector<std::string> sent;
  std::thread fingers([&] { Sleep(40); for (char k : keys) for (bool down : {true, false}) { const DWORD at = GetTickCount(); Key(k, down); char line[96]; std::snprintf(line, sizeof line, "    %5lu sent   %c%s took %lu", at - began, k, down ? "+" : "-", GetTickCount() - at); sent.push_back(line); Sleep(gap); } });
  if (hold) Sleep(hold); Pump(600 + DWORD(keys.size()) * 2 * gap); fingers.join(); Pump(400);
  std::printf("%s: the thread stands still for %lu ms\n", name, hold); for (auto& r : sent) std::puts(r.c_str()); for (auto& r : rows) std::puts(r.c_str()); std::fflush(stdout);
}
int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  DWORD value = 0, size = sizeof value; const auto rc = RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"LowLevelHooksTimeout", RRF_RT_ANY, nullptr, &value, &size); std::printf("LowLevelHooksTimeout: %ld %lu\n", rc, value);
  WNDCLASSW c{}; c.lpfnWndProc = Proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"HookProbe"; RegisterClassW(&c);
  HWND w = CreateWindowExW(WS_EX_TOPMOST, L"HookProbe", L"hook", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50, 500, 300, nullptr, nullptr, c.hInstance, nullptr);
  INPUT alt[2]{}; alt[0].type = alt[1].type = INPUT_KEYBOARD; alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU; alt[1].ki.dwFlags = KEYEVENTF_KEYUP; SendInput(2, alt, sizeof(INPUT)); SetForegroundWindow(w); SetFocus(w); Pump(500);
  std::printf("foreground: %d\n", GetForegroundWindow() == w);
  Case("no hook", 0, "AB", 30);
  hook = SetWindowsHookExW(WH_KEYBOARD_LL, Hook, GetModuleHandleW(nullptr), 0);
  Case("hook", 0, "AB", 30);
  for (DWORD hold : {150u, 280u, 400u, 900u, 1500u, 4000u}) { Case("held", hold, "CD", 30); Case("after", 0, "E", 30); }
  for (int n = 0; n < 4; ++n) { Case("held, many keys", 5000, "ABCDEFGHIJ", 5); Case("after", 0, "E", 30); }
  return 0;
}
