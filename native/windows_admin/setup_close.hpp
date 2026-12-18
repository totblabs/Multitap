#pragma once
// setup-close-v1: how the client's installer and uninstaller
// (apps/windows_host/src/setup_uninstall.hpp) ask a running client
// (apps/windows_client) to close. Their own page already said that open
// windows close and desktop connections end, so the app asks nothing more:
// like its own update, every remote window ends through its normal cleanup
// (the end of the connection, the mouse lock, the cursor, the clipboard),
// then the sign-in ends and the app exits. The app's main window answers
// kAccepted, and the setup waits up to kGraceMs before its plain WM_CLOSE; an
// earlier client, which gives no answer, gets that WM_CLOSE at once.
#include <windows.h>

namespace multitap::setup_close {
// A registered message; 0 when Windows could not register it (then nothing is
// sent and nothing answered).
inline UINT Message() {
  static const UINT value = RegisterWindowMessageW(L"Multitap.SetupClose.v1");
  return value;
}
inline constexpr LRESULT kAccepted = 0x4D534331;  // "MSC1"
// The app gives its remote windows 15 s to end; the end of the sign-in takes
// up to 4 s more.
inline constexpr DWORD kGraceMs = 20000;
}  // namespace multitap::setup_close
