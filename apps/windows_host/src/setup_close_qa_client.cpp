// A stand-in client for the setup's process stop (setup_client_installation_test.cpp),
// copied as Multitap.exe into the test's throwaway install folder. Never packaged.
// Its top-level window behaves like the app's main window:
//   new:  accepts setup-close-v1 and ends by itself [delay] ms later (exit code 7),
//         like an app whose remote windows end through their normal cleanup; a
//         plain WM_CLOSE only asks (nothing happens).
//   old:  an earlier app without setup-close-v1; a plain WM_CLOSE ends it (exit code 8).
//   asks: without setup-close-v1, and a plain WM_CLOSE only asks: only a
//         termination ends it.
// Usage: <mode> <delay ms> <name of the event set once the window exists>
#include <windows.h>
#include <string>
#include "../../../native/windows_admin/setup_close.hpp"

namespace {
int g_mode = 0;
UINT g_delay = 0;
LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  const UINT setup_close = multitap::setup_close::Message();
  if (g_mode == 0 && setup_close && message == setup_close) {
    SetTimer(window, 1, g_delay, nullptr);
    return multitap::setup_close::kAccepted;
  }
  if (message == WM_TIMER && wparam == 1) {
    KillTimer(window, 1);
    PostQuitMessage(7);
    return 0;
  }
  if (message == WM_CLOSE) {
    if (g_mode == 1) PostQuitMessage(8);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 4) return 2;
  const std::wstring mode = argv[1];
  g_mode = mode == L"new" ? 0 : mode == L"old" ? 1 : 2;
  g_delay = UINT(_wtoi(argv[2]));
  WNDCLASSW type{};
  type.lpfnWndProc = Procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"MultitapSetupCloseQaClient";
  if (!RegisterClassW(&type)) return 3;
  const HWND window = CreateWindowExW(0, type.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, type.hInstance, nullptr);
  if (!window) return 4;
  if (const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, argv[3])) {
    SetEvent(ready);
    CloseHandle(ready);
  }
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  DestroyWindow(window);
  return int(message.wParam);
}
