// What the client's main window does for each way it can be asked to close
// (main_window_close.h): the user's X goes to the tray, a quit request exits
// (asking first only when remote connections would end), and Windows logoff
// and shutdown are never blocked and never ask anything.
#include "main_window_close.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace multitap::close;

// The app's own work while Windows ends the session: a timer on this thread
// stands for the app's messages (its answer arrives as one of them).
bool g_answered = false;
void CALLBACK Answer(HWND window, UINT, UINT_PTR id, DWORD) {
  KillTimer(window, id);
  g_answered = true;
}
ULONGLONG Elapsed(ULONGLONG since) { return GetTickCount64() - since; }

void requireAt(bool ok, int line) {
  if (!ok) throw std::runtime_error("Main window close QA failed at line " + std::to_string(line));
}
#define require(ok) requireAt((ok), __LINE__)

State Main(bool tray_ready, bool allowed = false, bool sessions = false, bool ending = false) {
  State state;
  state.tray_enabled = true;
  state.tray_ready = tray_ready;
  state.allowed = allowed;
  state.sessions = sessions;
  state.session_ending = ending;
  return state;
}
}  // namespace

int main() {
  try {
    // X / Alt+F4 / system menu: to the tray, whatever else is going on.
    require(Decide(Origin::kUserClose, Main(true)) == Action::kHideToTray);
    require(Decide(Origin::kUserClose, Main(true, false, true)) == Action::kHideToTray);   // sessions stay open
    require(Decide(Origin::kUserClose, Main(true, true)) == Action::kHideToTray);          // even right after a quit allowance
    // No icon in the notification area (no Explorer): a hidden window could not
    // come back, so the app asks as it always did.
    require(Decide(Origin::kUserClose, Main(false)) == Action::kAskApp);
    require(Decide(Origin::kUserClose, Main(false, false, true)) == Action::kAskApp);

    // A quit request (tray / account menu 완전 종료, the installer, Task Manager).
    require(Decide(Origin::kQuitRequest, Main(true)) == Action::kExit);                    // nothing open: at once, no dialog
    require(Decide(Origin::kQuitRequest, Main(false)) == Action::kExit);                   // the icon does not matter
    require(Decide(Origin::kQuitRequest, Main(true, false, true)) == Action::kAskApp);     // connections would end: confirm
    require(Decide(Origin::kQuitRequest, Main(true, true, true)) == Action::kPass);        // the app already confirmed
    require(Decide(Origin::kQuitRequest, Main(true, true, false)) == Action::kPass);

    // The installer or the uninstaller (setup-close-v1): its page already said that connections end.
    require(Decide(Origin::kSetupClose, Main(true)) == Action::kExit);                     // nothing open: at once
    require(Decide(Origin::kSetupClose, Main(false)) == Action::kExit);
    require(Decide(Origin::kSetupClose, Main(true, false, true)) == Action::kCloseSessions);  // never the question
    require(Decide(Origin::kSetupClose, Main(false, false, true)) == Action::kCloseSessions);
    require(Decide(Origin::kSetupClose, Main(true, true, true)) == Action::kCloseSessions);   // a confirmed quit: the same

    // Logoff and shutdown: never a question, never a tray detour.
    for (const auto origin : {Origin::kUserClose, Origin::kQuitRequest, Origin::kSetupClose})
      for (const bool sessions : {false, true})
        for (const bool tray : {false, true})
          require(Decide(origin, Main(tray, false, sessions, true)) == Action::kPass);

    // Windows that are not the tray-enabled main window keep their own handling.
    State session_window;   // remote session windows, Host settings, QA fixtures
    for (const auto origin : {Origin::kUserClose, Origin::kQuitRequest, Origin::kSetupClose}) {
      require(Decide(origin, session_window) == Action::kPass);
      session_window.tray_ready = true;
      session_window.sessions = true;
      require(Decide(origin, session_window) == Action::kPass);
    }

    // WM_QUERYENDSESSION / WM_ENDSESSION.
    bool ending = false;
    LRESULT result = 99;
    int cleanups = 0;
    const auto cleanup = [&] { ++cleanups; };
    require(HandleSessionEnd(WM_QUERYENDSESSION, 0, ending, result, cleanup) && result == TRUE && !ending && cleanups == 0);
    require(HandleSessionEnd(WM_QUERYENDSESSION, ENDSESSION_CLOSEAPP, ending, result, cleanup) && result == TRUE);
    require(HandleSessionEnd(WM_ENDSESSION, FALSE, ending, result, cleanup) && result == 0 && !ending && cleanups == 0);
    require(HandleSessionEnd(WM_ENDSESSION, TRUE, ending, result, cleanup) && result == 0 && ending && cleanups == 1);
    require(HandleSessionEnd(WM_ENDSESSION, FALSE, ending, result, cleanup) && !ending);   // cancelled later
    require(!HandleSessionEnd(WM_CLOSE, 0, ending, result, cleanup));
    require(!HandleSessionEnd(WM_SYSCOMMAND, SC_CLOSE, ending, result, cleanup));
    require(HandleSessionEnd(WM_ENDSESSION, TRUE, ending, result, nullptr) && ending);     // no cleanup callback is fine

    // Before answering WM_ENDSESSION the app finishes what must reach the
    // server, on this thread's messages, for at most the limit, once.
    const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    require(window != nullptr);
    {
      bool started = false, waited = false;
      int asks = 0;
      const auto ask = [&] { ++asks; g_answered = false; return SetTimer(window, 1, 300, Answer) != 0; };
      const auto done = [] { return g_answered; };
      ULONGLONG since = GetTickCount64();
      require(HandleSessionEnd(WM_ENDSESSION, TRUE, ending, result,
                               [&] { waited = WaitBeforeSessionEnds(started, ask, done, 2000); }) && ending);
      const ULONGLONG answered_after = Elapsed(since);
      require(waited && asks == 1 && g_answered);
      require(answered_after >= 250 && answered_after < 1900);   // waited for the answer, not for the limit
      // Another window of the app hears it too: it answers at once.
      since = GetTickCount64();
      require(!WaitBeforeSessionEnds(started, ask, done, 2000) && asks == 1 && Elapsed(since) < 100);
      // Cancelled (another program said no): nothing to wait for.
      bool fresh = false;
      require(HandleSessionEnd(WM_ENDSESSION, FALSE, ending, result,
                               [&] { WaitBeforeSessionEnds(fresh, ask, done, 2000); }) && !fresh && asks == 1);
    }
    {
      // The app never answers: Windows is not held past the limit.
      bool started = false;
      const ULONGLONG since = GetTickCount64();
      require(!WaitBeforeSessionEnds(started, [] { return true; }, [] { return false; }, 400));
      const ULONGLONG after = Elapsed(since);
      require(after >= 380 && after < 1500);
    }
    {
      // The app is not listening (not signed in, Host settings): no wait.
      bool started = false;
      const ULONGLONG since = GetTickCount64();
      require(!WaitBeforeSessionEnds(started, [] { return false; }, [] { return false; }, 2000) && started);
      require(Elapsed(since) < 100);
    }
    {
      // A WM_QUIT met while waiting is put back for the program's own loop.
      bool started = false;
      require(!WaitBeforeSessionEnds(started, [] { PostQuitMessage(7); return true; }, [] { return false; }, 2000));
      MSG quit{};
      require(PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) && quit.message == WM_QUIT && quit.wParam == 7);
    }
    DestroyWindow(window);

    std::cout << "{\"passed\":true,\"closeToTray\":true,\"quitRequest\":true,\"shutdownNotBlocked\":true,\"shutdownSignsOut\":true}\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
