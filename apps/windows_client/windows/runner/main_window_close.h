#ifndef MULTITAP_MAIN_WINDOW_CLOSE_H_
#define MULTITAP_MAIN_WINDOW_CLOSE_H_

#include <windows.h>

#include <functional>

namespace multitap::close {

// What the client's main window does when it is asked to close (closing
// goes to the tray). Two different requests reach it:
//  - kUserClose: the user's X, Alt+F4, the system menu or the taskbar menu.
//    Windows sends WM_SYSCOMMAND/SC_CLOSE for these. The window rests in the
//    notification area instead of ending the program.
//  - kQuitRequest: a plain WM_CLOSE with no SC_CLOSE before it: the client's
//    own 완전 종료 (tray menu, account menu), the installer's CloseMainWindow,
//    Task Manager's "End task". This is a request to exit.
//  - kSetupClose: setup-close-v1 (native/windows_admin/setup_close.hpp): the
//    installer or the uninstaller closes the app. Its own page already said
//    that open windows close and connections end, so nothing is asked.
enum class Origin { kUserClose, kQuitRequest, kSetupClose };

enum class Action {
  kPass,        // not ours to decide: the window's ordinary handling follows
  kHideToTray,  // hide the window; the program, the sign-in and sessions stay
  kExit,        // end now, without a question (nothing would be lost)
  kAskApp,      // the app asks in its own dialog first
  kCloseSessions,  // every remote window ends through its normal cleanup
                   // (like the app's own update), then the app exits
};

struct State {
  // The main client window with a notification-area icon capability. False for
  // remote session windows, Host settings and the isolated QA fixtures, which
  // keep their own close handling untouched.
  bool tray_enabled = false;
  // The icon is actually in the notification area right now. Without it a
  // hidden window could not be brought back, so X asks as before.
  bool tray_ready = false;
  // The app already allowed this close (its own confirmation ran).
  bool allowed = false;
  // Remote session windows are open: exiting would end those connections.
  bool sessions = false;
  // Windows is logging off or shutting down.
  bool session_ending = false;
};

inline Action Decide(Origin origin, const State& state) {
  if (!state.tray_enabled) return Action::kPass;
  // Windows never waits for a question: logoff and shutdown end quietly.
  if (state.session_ending) return Action::kPass;
  if (origin == Origin::kUserClose)
    return state.tray_ready ? Action::kHideToTray : Action::kAskApp;
  if (origin == Origin::kSetupClose)
    return state.sessions ? Action::kCloseSessions : Action::kExit;
  if (state.allowed) return Action::kPass;
  return state.sessions ? Action::kAskApp : Action::kExit;
}

// Windows asks every top-level window before logoff/shutdown. Answering TRUE
// is "never block it". When the session really ends only the quick cleanup
// runs (the tray icon, WaitBeforeSessionEnds), never a dialog.
// Returns whether [message] was one of these two; [result] is then the answer.
inline bool HandleSessionEnd(UINT message, WPARAM wparam, bool& ending,
                             LRESULT& result,
                             const std::function<void()>& on_ending) {
  if (message == WM_QUERYENDSESSION) {
    result = TRUE;
    return true;
  }
  if (message == WM_ENDSESSION) {
    ending = wparam != FALSE;  // FALSE: another program vetoed it
    if (ending && on_ending) on_ending();
    result = 0;
    return true;
  }
  return false;
}

// Windows is really ending the session (WM_ENDSESSION TRUE): it ends this
// process once every window has answered, without another message. Before the
// answer the app sends what must reach the server (the end of each open
// connection, the end of the sign-in; left out, the relay holds each desktop
// for a lost client and the sign-in stays open until the idle limit). [ask]
// starts that and says whether the app took it; this thread's messages are
// then pumped, since the app's work runs on them, until [done] or [limit_ms].
// Once per process ([started]): whichever window hears it first waits, the
// others answer at once. A WM_QUIT met on the way is put back for the outer
// loop. Returns whether the app finished in time.
inline bool WaitBeforeSessionEnds(bool& started,
                                  const std::function<bool()>& ask,
                                  const std::function<bool()>& done,
                                  DWORD limit_ms) {
  if (started) return false;
  started = true;
  if (!ask || !ask()) return false;
  const ULONGLONG deadline = GetTickCount64() + limit_ms;
  for (;;) {
    if (done && done()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now),
                                QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) {
        PostQuitMessage(static_cast<int>(message.wParam));
        return done && done();
      }
      TranslateMessage(&message);
      DispatchMessageW(&message);
      if (done && done()) return true;
      if (GetTickCount64() >= deadline) break;
    }
  }
}

}  // namespace multitap::close

#endif  // MULTITAP_MAIN_WINDOW_CLOSE_H_
