#pragma once
#include <WebView2.h>

namespace multitap {
// Which WebView2 ProcessFailed kinds end the Console window (WebView2.idl):
// the browser process that ended (the WebView is closed) and the page's own
// renderer that ended (the page is an error page now, and its one-time sign-in
// cannot be loaded again). WebView2 recreates GPU, utility and sandbox helper
// processes by itself, a frame renderer serves only subframes, and an
// unresponsive renderer is reported every few seconds until it answers again:
// the page and its console connection go on, so the window stays.
inline bool ConsoleProcessFailureFatal(COREWEBVIEW2_PROCESS_FAILED_KIND kind) {
  return kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED;
}
}  // namespace multitap
