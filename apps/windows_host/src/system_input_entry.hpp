#pragma once
// The system injector's process entry (system_input.hpp): the SYSTEM child the
// service starts on winsta0\Default for a stream whose worker cannot reach
// elevated windows, or whose client may hold the mouse. Three inherited handles arrive on its command line (the read
// end of the service's input pipe, a wait handle of the stream's user worker, a
// 64-byte section for its counts), and a fourth for the held pointer's records
// (held_input.hpp). It opens nothing by name, captures nothing,
// has no socket, and exits when the service closes the pipe, the worker exits,
// or its session is no longer the unlocked console session of the stream's user.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cmath>
#include <optional>
#include <string>

#include "agent.hpp"  // host::RemoteInput only
#include "held_pointer_windows.hpp"
#include "secure_desktop_capture.hpp"   // attachInputDesktop, physicalDesktopBounds
#include "secure_desktop_ipc.hpp"
#include "secure_desktop_transport.hpp"
#include "signin_worker_native.hpp"  // native::observeConsole, observeWorker
#include "stream_priority.hpp"
#include "system_input.hpp"
#include "touch_input.hpp"
#include "pen_input.hpp"
#include "usb_virtual_mouse.hpp"

namespace host::sysinput::entry {

inline secure::ConsoleView consoleView() noexcept {
  secure::ConsoleView v;
  try {
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return v;
    const auto facts = host::signin::native::observeConsole(session);
    v.session = facts.session;
    v.observedAt = facts.observedAt;
    if (facts.valid) {
      v.unlocked = facts.windows == host::signin::WindowsState::unlocked;
      v.noUser = facts.windows == host::signin::WindowsState::noUser;
      v.signedInSid = facts.signedInSid;
    }
  } catch (...) {
    v = {};
  }
  return v;
}

inline InjectorView selfView() noexcept {
  InjectorView v;
  try {
    const auto facts = host::signin::native::observeWorker();
    v.isSystem = facts.localSystem;
    v.session = facts.session;
    v.winSta0 = facts.stationWinSta0;
    v.inputDefault = facts.inputDefault;
  } catch (...) {
    v = {};
  }
  return v;
}

// Returns 0 on a clean end (the service or the worker is gone), non-zero when the
// scope was lost or the command line was not the service's.
inline int command(int argc, const wchar_t* const* argv) noexcept {
  try {
    const auto parsed = secure::entry::parseInjectorCommand(argc, argv);
    if (!parsed) return ERROR_INVALID_PARAMETER;
    host::signin::native::Handle input(parsed->input), worker(parsed->worker), status(parsed->status), ready(parsed->ready), reports(parsed->reports);
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (GetFileType(input.get()) != FILE_TYPE_PIPE || (parsed->reports && GetFileType(reports.get()) != FILE_TYPE_PIPE)) return ERROR_INVALID_HANDLE;
    if (WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT) return ERROR_INVALID_HANDLE;
    auto* view = static_cast<uint8_t*>(MapViewOfFile(status.get(), FILE_MAP_WRITE, 0, 0, sizeof(secure::ipc::FrameHeader)));
    if (!view) return ERROR_INVALID_HANDLE;
    struct Unmap { uint8_t* p; ~Unmap() { UnmapViewOfFile(p); } } unmap{view};
    // Input waits for no program of the user's, as in the stream worker.
    const StreamPriority priority;

    InjectorConfig config;
    config.session = parsed->session;
    config.userSid = parsed->sid;
    config.grants = {(parsed->grants & 1u) != 0, (parsed->grants & 2u) != 0, (parsed->grants & 4u) != 0, (parsed->grants & 16u) != 0};

    secure::ipc::InputCounts counts;
    const auto publish = [&] { secure::ipc::writeInputCounts(view, counts); };
    // SendInput's absolute positions are fractions of the physical virtual
    // desktop (DXGI; read again when the area changes: a mode change moved it).
    RECT desktop = secure::physicalDesktopBounds();
    const RemotePointerBounds bounds = [&desktop] { return desktop.right > desktop.left ? desktop : remotePointerDesktopBounds(); };
    const auto send = [&counts](INPUT& event) -> UINT {
      UINT sent = SendInput(1, &event, sizeof(event));
      if (sent != 1) {
        // The thread may not be on the input desktop any more: join it again
        // (the user's desktop only) and try once more.
        counts.lastError = GetLastError();
        if (secure::attachInputDesktop(L"Default")) sent = SendInput(1, &event, sizeof(event));
        if (sent != 1) { counts.lastError = GetLastError(); ++counts.sendFailed; }
      }
      return sent;
    };
    // The pen (pen-input-v1) is said again by this loop (io.tick below), not by a thread of its own: every
    // injection of this process comes from the one thread that joins the input desktop.
    RemoteInput injector(send, false, bounds, nativeTouchInjection(), {}, nativePenInjection());
    // The keypad follows the client's NumLock here as in the worker.
    injector.numLock([] { return (GetKeyState(VK_NUMLOCK) & 1) != 0; });
    injector.penButton(penButtonWay);

    // The stream's rectangle for positions that are fractions of the picture (one stream), the whole
    // physical desktop for positions that are desktop pixels (independent outputs, placed by the worker's
    // track plan). A pixel that is not on the desktop is refused, never moved onto it.
    RECT streamArea{};
    // The client holds the mouse (held_pointer.hpp). The Host's USB mouse is the service's: its reports, and how the pointer
    // stands for the client, leave as records.
    secure::entry::RecordWriter records(parsed->reports);
    const auto record = [&records](const auto& what) { const auto bytes = held::packed(what); return records.write(bytes.data(), uint32_t(bytes.size())); };
    std::optional<held::HeldPointer> pointer;
    auto os = held::windowsOs(std::wstring(parsed->sid.begin(), parsed->sid.end()));
    os.listed = [] { return held::windowsLists(usb::vmouse::vendor, usb::vmouse::pointer.product); };
    os.report = [&](const held::Report& report) { return record(report); };
    os.put = [&](const held::Spot& at) {
      const RECT all = bounds();
      if (all.right - all.left < 2 || all.bottom - all.top < 2) return;
      INPUT event{};
      event.type = INPUT_MOUSE;
      // The middle of the pixel's share, so that Windows' rounding ends on that pixel.
      event.mi.dx = LONG((int64_t(at.x - all.left) * 65536 + 32768) / (all.right - all.left));
      event.mi.dy = LONG((int64_t(at.y - all.top) * 65536 + 32768) / (all.bottom - all.top));
      event.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
      (void)send(event);
    };
    os.nudge = [&](int32_t dx, int32_t dy) {
      INPUT event{};
      event.type = INPUT_MOUSE;
      event.mi.dx = dx; event.mi.dy = dy; event.mi.dwFlags = MOUSEEVENTF_MOVE;
      (void)send(event);
    };
    os.lift = [&](uint8_t buttons) {
      for (size_t i = 0; i < std::size(held::buttonNames); ++i) if (buttons >> i & 1) {
        INPUT event{};
        event.type = INPUT_MOUSE;
        remotePointerButtonInput(event.mi, held::buttonNames[i], false);
        (void)send(event);
      }
    };
    os.tell = [&](const held::Told& told) { (void)record(held::standing(told, streamArea, told.device)); };
    pointer.emplace(std::move(os));

    InjectorExit exit = InjectorExit::badConfig;
    {
      secure::entry::InputReader reader(input.get());
      InjectorIo io;
      io.console = [] { return consoleView(); };
      io.self = [] { return selfView(); };
      io.nowMs = [] { return uint64_t(GetTickCount64()); };
      io.next = [&](uint32_t microseconds) { return reader.wait(microseconds); };
      io.attach = [] { return secure::attachInputDesktop(L"Default"); };
      io.inject = [&](const Json& message) {
        const auto* fields = std::get_if<Json::Object>(&message.value);
        if (fields && (fields->contains(placedX) || fields->contains(placedY))) {
          if (desktop.right <= desktop.left) desktop = secure::physicalDesktopBounds();
          auto placed = placeOnDesktop(message, Area{desktop.left, desktop.top, desktop.right, desktop.bottom});
          if (!placed) {
            // The outputs may just have changed: read the desktop once more before refusing.
            desktop = secure::physicalDesktopBounds();
            placed = placeOnDesktop(message, Area{desktop.left, desktop.top, desktop.right, desktop.bottom});
            if (!placed) return false;
          }
          injector.area(desktop);
          return injector.apply(*placed);
        }
        // Also after the hold, while a button that its mouse pressed is down.
        if (pointer->on() || pointer->holdsButtons()) if (const auto event = held::heldEvent(message, streamArea, bounds)) {
          const auto left = pointer->event(*event);
          if (left == held::Do::done) return true;
          if (left == held::Do::refused) return false;
          if (left == held::Do::bare) {
            pointer->behind();
            if (event->kind != held::Event::Kind::wheel || !event->horizontal) return injector.apply(held::withoutPlace(message));
            // A sideways step without a place is refused there (validWheelAxis): this one goes where the pointer is.
            INPUT step{};
            step.type = INPUT_MOUSE;
            step.mi.dwFlags = MOUSEEVENTF_HWHEEL; step.mi.mouseData = DWORD(event->delta);
            return send(step) == 1;
          }
        }
        pointer->behind();
        if (fields && (fields->contains("x") || fields->contains("y"))) injector.area(streamArea);
        // Relative movement needs some output to move on, not a position: without a stream rectangle
        // (independent outputs send none) that is the desktop.
        else if (streamArea.right <= streamArea.left && message.get("event").string() == "moveRelative") injector.area(desktop);
        return injector.apply(message);
      };
      io.text = [&](const Json& message) { pointer->behind(); return injector.text(message); };
      io.touch = [&](const Json& message) { pointer->behind(); pointer->finger(); return injector.touch(message); };
      io.pen = [&](const Json& message) { pointer->behind(); pointer->finger(); return injector.pen(message); };
      io.finger = [&] { pointer->finger(); };
      io.area = [&](const Json& message) {
        const auto area = parseArea(message);
        if (!area) return false;
        streamArea = RECT{area->left, area->top, area->right, area->bottom};
        injector.area(streamArea);
        desktop = secure::physicalDesktopBounds();
        // The client's shares are of this rectangle: told again.
        pointer->again();
        return true;
      };
      if (parsed->reports) {
        io.hold = [&](const Json& message) {
          const auto want = held::parseHold(message);
          if (want) pointer->hold(want->on, want->device);
          return want.has_value();
        };
        io.away = [&] { pointer->pause(); };
      }
      // Between two inputs: the held pointer's own work, and the pen said again while it is down or in range
      // (Windows lifts a pen that gets no frame for about half a second).
      io.tick = [&, held = parsed->reports != nullptr]() -> uint32_t {
        uint32_t wait = held && pointer->on() ? pointer->tick() : idleWaitUs;
        if (injector.penPlace() != RemotePen::Place::away) { injector.penTick(); wait = std::min<uint32_t>(wait, penTickWaitUs); }
        return wait;
      };
      io.ready = [&] { if (parsed->ready) SetEvent(ready.get()); };
      io.release = [&] {
        pointer->letGo();
        for (int attempt = 0; attempt < 3 && (injector.pending() || injector.touchHeld() || injector.strokeHeld() || injector.penPlace() != RemotePen::Place::away); ++attempt) {
          injector.reset();
          if (injector.pending()) Sleep(20);
        }
      };
      // Also when the service no longer takes the records: it starts another injector for a client that holds the mouse.
      io.stopped = [&] { return reader.closed() || records.broken() || WaitForSingleObject(worker.get(), 0) != WAIT_TIMEOUT; };
      io.note = [&](Note what) {
        if (what == Note::received) ++counts.received;
        else if (what == Note::injected) ++counts.injected;
        else if (what == Note::dropped) ++counts.dropped;
        else if (what == Note::refused) ++counts.refused;
        else ++counts.offDesktop;
        publish();
      };
      exit = runSystemInput(config, io);
      pointer->hold(false, false);
      if (parsed->reports) {
        (void)record(pointer->counts());
        for (const held::Stay& stay : pointer->stays()) (void)record(stay);
      }
    }
    publish();
    return exit == InjectorExit::transportClosed ? 0 : 64 + int(exit);
  } catch (...) {
    return ERROR_INVALID_DATA;
  }
}

}  // namespace host::sysinput::entry
