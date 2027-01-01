#pragma once
// lock-stream-v1: the process entry of the helper (lock_stream_helper.hpp), the SYSTEM child the service starts on
// winsta0\Winlogon while the session of a marked stream is locked (secure_desktop_launch.hpp). What it shares comes as four
// inherited handles on its command line, as for the helper of a UAC prompt: the frame section and its event, the read end
// of the service's input pipe and a wait handle of the stream's worker. It opens nothing by name, has no encoder and no
// socket, writes no file and changes no setting of Windows: the picture is read with GDI, input goes in with SendInput,
// and the display is woken and kept on, for without it Windows draws nothing. It exits when the user's desktop is back
// after the unlock, the session is no longer the stream's, the service closes the pipe or the worker ends.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "agent.hpp"  // host::RemoteInput only
#include "lock_stream_helper.hpp"
#include "lock_stream_windows.hpp"       // ScreenPicture, primaryDisplay
#include "secure_desktop_capture.hpp"    // attachInputDesktop, physicalDesktopBounds
#include "secure_desktop_ipc.hpp"
#include "secure_desktop_transport.hpp"  // parseCommand, InputReader
#include "signin_worker_native.hpp"      // observeConsole, observeWorker

namespace host::lockstream::entry {

inline Seen look(uint32_t session) noexcept {
  Seen seen;
  try {
    const auto self = signin::native::observeWorker();
    seen.system = self.localSystem; seen.ownSession = self.session; seen.winSta0 = self.stationWinSta0;
    seen.threadWinlogon = self.threadWinlogon; seen.inputWinlogon = self.inputWinlogon; seen.inputDefault = self.inputDefault;
    const auto console = signin::native::observeConsole(session);
    seen.session = console.session;
    if (console.valid) {
      seen.sid = console.signedInSid;
      seen.state = console.windows == signin::WindowsState::locked ? Session::locked : console.windows == signin::WindowsState::unlocked ? Session::unlocked : console.windows == signin::WindowsState::noUser ? Session::nobody : Session::unknown;
    }
  } catch (...) { }
  return seen;
}

// Windows' lock app (the clock) is a window on the user's own desktop, and that desktop has the input while it lies there: the lock
// screen under it has neither a picture nor input. A person presses a key to see it, and so does this (pressCtrl, keyMay), only while
// the session is locked.
// A thread of its own: a thread has one desktop.
inline Lifted lift(uint32_t session, unsigned before) noexcept {
  Lifted done;
  try {
    std::thread([&] {
      // What Windows does not answer (a sign-out in this moment) is no key, not the end of this process.
      try {
        if (!secure::attachInputDesktop(L"Default")) return;
        done.front = inFront();
        const auto console = signin::native::observeConsole(session);
        if (!console.valid || console.windows != signin::WindowsState::locked) return;
        if (!keyMay(done.front, before)) { done.moved = wakeDisplay(); return; }
        done.pressed = pressCtrl();
      } catch (...) { }
    }).join();
  } catch (...) { }
  return done;
}

// Returns 0 on a clean end (the desktop is back, or the service or the worker is gone).
inline int command(int argc, const wchar_t* const* argv) noexcept {
  try {
    const auto parsed = secure::entry::parseCommand(argc, argv, secure::lockStreamHelperVerb);
    if (!parsed) return ERROR_INVALID_PARAMETER;
    // The four inherited handles are owned from here on.
    signin::native::Handle section(parsed->section), frameEvent(parsed->event), input(parsed->input), worker(parsed->worker);
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (GetFileType(input.get()) != FILE_TYPE_PIPE || WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT) return ERROR_INVALID_HANDLE;
    const uint32_t width = parsed->output.width, height = parsed->output.height;
    auto* view = static_cast<uint8_t*>(MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, secure::ipc::sectionBytes(width, height)));
    if (!view) return ERROR_INVALID_HANDLE;
    struct Unmap { uint8_t* p; ~Unmap() { UnmapViewOfFile(p); } } unmap{view};
    secure::ipc::writerInit(view, width, height);

    const HelperConfig config{parsed->session, parsed->sid, width, height};
    secure::ipc::InputCounts counts;
    // The primary display and the whole desktop, which SendInput's absolute places are fractions of.
    RECT display{}, desktop{};
    const auto displays = [&] {
      RECT now{};
      if (!primaryDisplay(now) || EqualRect(&now, &display)) return;
      display = now; desktop = secure::physicalDesktopBounds();
    };
    RemoteInput injector([&counts](INPUT& event) -> UINT {
      UINT sent = SendInput(1, &event, sizeof(event));
      if (sent != 1) {
        // The thread may have lost the input desktop: join it again (Winlogon only) and try once more.
        counts.lastError = GetLastError();
        if (secure::attachInputDesktop(L"Winlogon")) sent = SendInput(1, &event, sizeof(event));
        if (sent != 1) { counts.lastError = GetLastError(); ++counts.sendFailed; }
      }
      return sent;
    }, false, [&desktop] { return desktop.right > desktop.left ? desktop : remotePointerDesktopBounds(); });
    ScreenPicture screen{int(width), int(height)};
    (void)secure::attachInputDesktop(L"Winlogon");
    (void)SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    HelperExit exit = HelperExit::badConfig;
    {
      secure::entry::InputReader reader(input.get());
      bool asked = false, pointing = false;
      uint64_t woke = 0;
      // The display comes on for input. Not again and again where that does nothing.
      const auto light = [&] { if (const uint64_t now = GetTickCount64(); !woke || now - woke >= 3000) { woke = now; (void)wakeDisplay(); } };
      HelperIo io;
      io.look = [&] {
        auto seen = look(config.session);
        // The desktop may have been another one for a moment (the lock app, a changed display): this thread goes back.
        if (seen.inputWinlogon && !seen.threadWinlogon && secure::attachInputDesktop(L"Winlogon")) seen.threadWinlogon = true;
        return seen;
      };
      io.nowMs = [] { return uint64_t(GetTickCount64()); };
      io.lift = [&](unsigned before) { return lift(config.session, before); };
      io.capture = [&](std::vector<uint8_t>& picture) {
        if (!woke) light();
        displays();
        if (screen.picture(picture, pointing)) {
          // A lock screen is never all black: the display is off, and Windows draws nothing. What was seen last stays meanwhile.
          if (!screen.dark()) return true;
          light();
          return false;
        }
        RECT area{};
        // Not one display is on (a machine without a monitor): Windows is asked once to use what is connected.
        // Nothing is saved, and a machine with a display on is never touched.
        if (!asked && !primaryDisplay(area)) { asked = true; (void)SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND); }
        return false;
      };
      io.frame = [&](const std::vector<uint8_t>& picture) { secure::ipc::writeFrame(view, picture.data(), width, height); SetEvent(frameEvent.get()); return true; };
      io.alive = [&](uint32_t note) { secure::ipc::writeNote(view, note); secure::ipc::writeAlive(view); };
      io.nextInput = [&]() -> std::optional<Json> { return reader.pop(); };
      io.inject = [&](const Json& event) {
        const auto kind = event.get("event").string();
        if (kind == "text") return injector.text(event);
        displays();
        if (display.right <= display.left) return false;
        injector.area(display);
        if (kind == "move" || kind == "button") pointing = true;
        return injector.apply(onDisplay(event, fit(display.right - display.left, display.bottom - display.top, int(width), int(height)), int(width), int(height)));
      };
      // Whatever this helper still holds is let go of on the desktop that takes input now (after the unlock that is the
      // user's again): releases of its own presses only, never a new press.
      io.release = [&] {
        for (int attempt = 0; attempt < 3 && injector.pending(); ++attempt) {
          (void)secure::attachInputDesktop();
          injector.reset();
          if (injector.pending()) Sleep(20);
        }
      };
      io.stopped = [&] { return reader.closed() || WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT; };
      io.note = [&](secure::InputNote what) {
        if (what == secure::InputNote::received) ++counts.received;
        else if (what == secure::InputNote::dropped) ++counts.dropped;
        else if (what == secure::InputNote::injected) ++counts.injected;
        else ++counts.refused;
        secure::ipc::writeInputCounts(view, counts);
      };
      io.wait = [](uint32_t ms) { Sleep(ms); };
      exit = runHelper(config, io);
    }
    (void)SetThreadExecutionState(ES_CONTINUOUS);
    secure::ipc::writeState(view, exit == HelperExit::opened ? secure::ipc::stateEnded : secure::ipc::stateFailed);
    SetEvent(frameEvent.get());
    return exit == HelperExit::opened || exit == HelperExit::transportClosed ? 0 : 64 + int(exit);
  } catch (...) {
    return ERROR_INVALID_DATA;
  }
}

}  // namespace host::lockstream::entry
