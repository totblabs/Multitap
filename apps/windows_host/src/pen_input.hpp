#pragma once
// pen-input-v1 (docs/remote-session-protocol.md "Pen input"): the pen of a
// client's screen (the Android app's S Pen), injected as a Windows pen and not
// as a mouse, so Windows itself decides what a stroke means, as it does for a
// pen on a PC and for RDP's pen remoting: a drag pans, a drag after a rest or
// with the barrel button selects and drags, a tap clicks, a tap with the
// barrel button is a right click, and ink follows pressure and tilt.
//
// Windows has no InjectTouchInput for a pen. The only pen injection is a
// synthetic pointer device (CreateSyntheticPointerDevice(PT_PEN) and
// InjectSyntheticPointerInput, Windows 10 1809 and later). The three calls are
// looked up at run time, so the Host still starts on a Windows without them and
// does not advertise the protocol there.
//
// What Windows does with such a pen was asked on Windows Server 2022 (20348)
// and 2025 (26100) before this was written (tools/probes/pen, 12-30):
// - windows get PT_PEN pointers with pressure, tilt and the barrel and eraser
//   flags; a drag panned a plain list box, an edit control, Explorer's file
//   list and a page in Edge; with the barrel button it selected instead;
// - the button flags of a frame (FIRSTBUTTON, SECONDBUTTON) are worked out by
//   Windows from INCONTACT and the pen flags; none is set here;
// - a pen that is down or in range and gets no frame is lifted (taken out of
//   range) by Windows itself after about 0.5 s; the same frame again every
//   50 to 400 ms kept it for 12 s, every 800 ms did not;
// - the eraser is PEN_FLAG_INVERTED while the pen is in range and
//   PEN_FLAG_ERASER as well while it is down; ERASER without INVERTED before
//   the pen went down was dropped;
// - a pen may go down without a frame in range before it;
// - a stroke cannot be given up with a frame: POINTER_FLAG_CANCELED in any
//   combination reached the window as an ordinary lift (0x46000), and a pen
//   that had not moved clicked. Only destroying the device while the pen is
//   down did it: the window got its UP with CANCELED (0x4E000) and no click
//   followed (a stroke that had moved had begun its drag already, which then
//   ended). Destroying took 0.1 to 0.4 ms and a new device 0.3 to 1.3 ms.
//
// Positions: the device takes pixels counted from the top left corner of the
// virtual screen (Microsoft's description of InjectSyntheticPointerInput),
// where SendInput and InjectTouchInput take screen coordinates. The two differ
// when an output lies left of or above the primary one, so the virtual
// screen's corner is subtracted here.
//
// The device belongs to its process: the per-session interactive worker or the
// SYSTEM injector of one stream (system_input.hpp). It is made at the first pen
// frame of a granted session and ends with that process, so a desktop that
// nobody draws on has no pen.
#include "cursor_channel.hpp"  // cursor::detail::monitorDpi
#include "support.hpp"
#include "touch_input.hpp"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>

namespace host {
inline constexpr const char* penInputProtocol = "pen-input-v1";
// How often a pen that is down or in range is said again while the client sends
// nothing (Windows lifts it after about 0.5 s), and how long it may stay there
// without any client frame (a client that is stuck cannot hold a pen down for
// ever; the app says "still here" every five seconds).
inline constexpr std::chrono::milliseconds penKeepAlivePeriod{50};
inline constexpr std::chrono::seconds penHoldLimit{30};
// A device Windows refused a frame for (while its pen was not down) is not made anew before this.
inline constexpr std::chrono::milliseconds penDeviceRest{500};

// session.start of an ordinary stream session whose broker granted it
// (independent outputs keep pointer and key input only).
inline bool penInputSessionRequested(const Json& start) {
  return start.get("type").string() == "session.start" && start.get("mode").string() == "stream" &&
         start.get("penInputProtocol").string() == penInputProtocol && start.get("mediaProtocol").string().empty();
}

// hover: in range, not down. down, move, up: a stroke; after up the pen is
// still in range. out: it left the range. cancel: the stroke is abandoned and
// the pen is gone.
enum class PenPhase { hover, down, move, up, out, cancel };
struct PenInput {
  PenPhase phase = PenPhase::hover;
  double x = 0, y = 0;                  // 0..1 over the streamed source rectangle
  std::optional<double> pressure;       // 0..1
  std::optional<double> tiltX, tiltY;   // degrees, -90..90, both or neither
  bool barrel = false, eraser = false;
};

// One valid {"type":"input","event":"pen","phase":...,"x":..,"y":..} message (an
// optional sessionId added by the service is the only other field allowed
// beside pressure, tiltX, tiltY, barrel and eraser). Refused as a whole: an
// unknown phase, a position or pressure outside 0..1, one tilt without the
// other or outside -90..90, a barrel or eraser that is not true or false, or
// any other field.
inline std::optional<PenInput> penInputFrame(const Json& message) {
  const auto* fields = std::get_if<Json::Object>(&message.value);
  if (!fields || message.get("type").string() != "input" || message.get("event").string() != "pen") return {};
  for (const auto& [key, item] : *fields) {
    (void)item;
    if (key != "type" && key != "event" && key != "phase" && key != "x" && key != "y" && key != "pressure" && key != "tiltX" && key != "tiltY" &&
        key != "barrel" && key != "eraser" && key != "sessionId") return {};
  }
  const auto number = [&](const char* key, double low, double high) -> std::optional<double> {
    const auto* value = std::get_if<double>(&message.get(key).value);
    if (!value || !std::isfinite(*value) || *value < low || *value > high) return {};
    return *value;
  };
  PenInput pen;
  const auto* phase = std::get_if<std::string>(&message.get("phase").value);
  if (!phase) return {};
  if (*phase == "hover") pen.phase = PenPhase::hover;
  else if (*phase == "down") pen.phase = PenPhase::down;
  else if (*phase == "move") pen.phase = PenPhase::move;
  else if (*phase == "up") pen.phase = PenPhase::up;
  else if (*phase == "out") pen.phase = PenPhase::out;
  else if (*phase == "cancel") pen.phase = PenPhase::cancel;
  else return {};
  const auto x = number("x", 0, 1), y = number("y", 0, 1);
  if (!x || !y) return {};
  pen.x = *x; pen.y = *y;
  if (fields->contains("pressure")) { pen.pressure = number("pressure", 0, 1); if (!pen.pressure) return {}; }
  if (fields->contains("tiltX") != fields->contains("tiltY")) return {};
  if (fields->contains("tiltX")) {
    pen.tiltX = number("tiltX", -90, 90); pen.tiltY = number("tiltY", -90, 90);
    if (!pen.tiltX || !pen.tiltY) return {};
  }
  for (const auto& [key, target] : {std::pair<const char*, bool*>{"barrel", &pen.barrel}, std::pair<const char*, bool*>{"eraser", &pen.eraser}}) {
    if (!fields->contains(key)) continue;
    const auto* value = std::get_if<bool>(&message.get(key).value);
    if (!value) return {};
    *target = *value;
  }
  return pen;
}

// pen-button-drag-v1: what the window under the pen makes of the side button.
// Windows hands a program the side button as a right button, and what a
// program does with a drag of it is its own: an edit control selects, Edge
// selects and opens its menu at the lift, its address bar only opens it, Naver
// Whale takes it for its mouse gestures (Whale 5.41 and Edge 159 on Windows
// Server 2022 and 2025, tools/probes/pen/browser-drag.ps1; Edge also with a
// real S Pen, 12-31). So the drag goes in as the left mouse button's
// over every window, without an exception (the owner, 12-31: the pen has to do
// the same everywhere).
struct PenButtonWay {
  // How far (desktop pixels, either way) a stroke that began with the side
  // button goes before it is a drag; 0 (no window there): the stroke stays
  // the pen's. A hand that taps is never quite still, and a tap stays a right
  // click.
  LONG dragStart = 0;
  // The window passes over the mouse for a while after a pen (penMouseRest):
  // a pen that only hovers over it goes in as the mouse, too.
  bool chromium = false;
};
// Chromium's windows by their class, in a browser, an app made with it and a
// page inside another program's window alike.
inline bool chromiumWindow(HWND window) {
  for (int depth = 0; window && depth < 16; ++depth, window = GetAncestor(window, GA_PARENT)) {
    wchar_t name[64]{};
    if (GetClassNameW(window, name, int(std::size(name))) > 0 && std::wstring_view(name).starts_with(L"Chrome_")) return true;
  }
  return false;
}
// Asked for every frame of a pen that hovers, so the last window's answer is
// kept.
inline PenButtonWay penButtonWay(POINT at) {
  struct Asked { HWND window = nullptr; DWORD process = 0; bool chromium = false; };
  thread_local Asked last;
  const HWND window = WindowFromPoint(at);
  DWORD process = 0;
  if (!window || !GetWindowThreadProcessId(window, &process) || !process) return {};
  if (window != last.window || process != last.process) last = Asked{window, process, chromiumWindow(window)};
  // The monitor's: a window of a program that does not know of scaling says 96 at any.
  const unsigned dpi = cursor::detail::monitorDpi(at);
  return {MulDiv(10, int(dpi ? dpi : USER_DEFAULT_SCREEN_DPI), USER_DEFAULT_SCREEN_DPI), last.chromium};
}

// For half a second after a pen's last word Chromium takes the mouse's moves
// and releases for ones Windows made out of the pen's and passes them over; a
// press gets through (Whale 5.41 and Edge 159 on Windows Server 2022 and 2025,
// 12-31, tools/probes/pen/pen-then-mouse.ps1: nothing of 500 ms, all from 520
// on, and a release alone selects nothing without a movement before it).
inline constexpr std::chrono::milliseconds penMouseRest{560};

// The injection calls, substitutable so tests emit no OS input. open: the
// synthetic pen device (false: this Windows has none, or refused it); inject:
// one frame, returning 0 or the Win32 error; origin: the top left corner of
// the virtual screen, which the device counts from; drop: the device is
// destroyed, which is how a pen that is down is given up (the next open makes
// a new one). An empty backend refuses every frame.
struct PenInjectionBackend {
  std::function<bool()> open;
  std::function<DWORD(const POINTER_PEN_INFO&)> inject;
  std::function<POINT()> origin;
  std::function<void()> drop;
  explicit operator bool() const { return open && inject && origin && drop; }
};

namespace pendetail {
// HSYNTHETICPOINTERDEVICE, POINTER_TYPE_INFO and the three calls as the Windows
// SDK declares them from Windows 10 1809 on; declared here so that neither the
// SDK's version switches nor an import table entry decide whether the Host starts.
using Device = void*;
struct TypeInfo {
  POINTER_INPUT_TYPE type;
  union { POINTER_TOUCH_INFO touchInfo; POINTER_PEN_INFO penInfo; };
};
using Create = Device(WINAPI*)(POINTER_INPUT_TYPE, ULONG, DWORD);
using Inject = BOOL(WINAPI*)(Device, const TypeInfo*, UINT32);
using Destroy = void(WINAPI*)(Device);
struct Calls { Create create = nullptr; Inject inject = nullptr; Destroy destroy = nullptr; explicit operator bool() const { return create && inject && destroy; } };
inline Calls calls() {
  const HMODULE user = GetModuleHandleW(L"user32.dll");
  if (!user) return {};
  return {reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(user, "CreateSyntheticPointerDevice"))),
          reinterpret_cast<Inject>(reinterpret_cast<void*>(GetProcAddress(user, "InjectSyntheticPointerInput"))),
          reinterpret_cast<Destroy>(reinterpret_cast<void*>(GetProcAddress(user, "DestroySyntheticPointerDevice")))};
}
}  // namespace pendetail

// This Windows has the pen injection calls (1809 and later). Whether a device
// can be made is only known when the first pen frame makes one.
inline bool penInjectionAvailable() { return bool(pendetail::calls()); }

inline PenInjectionBackend nativePenInjection() {
  struct State {
    pendetail::Calls calls = pendetail::calls(); pendetail::Device device = nullptr;
    ~State() { if (device && calls) calls.destroy(device); }
  };
  auto state = std::make_shared<State>();
  return {[state] {
            if (state->device) return true;
            if (!state->calls) { SetLastError(ERROR_NOT_SUPPORTED); return false; }
            // One pen. POINTER_FEEDBACK_DEFAULT (1): Windows shows what it shows for a pen on this PC.
            state->device = state->calls.create(PT_PEN, 1, 1);
            return state->device != nullptr;
          },
          [state](const POINTER_PEN_INFO& frame) -> DWORD {
            if (!state->device) return ERROR_INVALID_HANDLE;
            pendetail::TypeInfo info{};
            info.type = PT_PEN; info.penInfo = frame;
            return state->calls.inject(state->device, &info, 1) ? DWORD(0) : GetLastError();
          },
          [] { return POINT{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)}; },
          [state] {
            if (state->device && state->calls) state->calls.destroy(state->device);
            state->device = nullptr;
          }};
}

// The one pen of one worker and its injection. Thread-safe; the optional
// keep-alive thread starts when the pen first comes into range.
class RemotePen {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;
  enum class Place { away, hovering, down };
  struct Stats { uint64_t frames = 0, injections = 0, failures = 0, keepAlives = 0, strokes = 0, givenUp = 0, lostLifts = 0, devicesDropped = 0; DWORD lastError = 0; };
  RemotePen(PenInjectionBackend backend, std::function<RECT()> bounds, bool automaticKeepAlive)
      : backend_(std::move(backend)), bounds_(std::move(bounds)), automatic_(automaticKeepAlive) {}
  ~RemotePen() {
    { std::lock_guard lock(mutex_); closing_ = true; releaseLocked(); }
    wake_.notify_all();
    if (keeper_.joinable()) keeper_.join();
  }
  RemotePen(const RemotePen&) = delete;
  RemotePen& operator=(const RemotePen&) = delete;

  // One validated client frame, mapped onto `area` (the streamed source
  // rectangle in screen coordinates). False when refused: nothing of it was
  // injected (no area, no backend, no device), or an injection failed (then
  // the pen was taken away and forgotten, its device with it, and a stroke
  // given up). move, up, out and cancel of a pen this worker no longer holds
  // (taken away by a reset the client had not seen yet) are passed over.
  // A pen that hovers or comes down while this holds it down has lifted
  // without its "up" getting here: that stroke is given up (never ended as a
  // tap at the old place), and the frame is a pen that comes back.
  bool apply(const PenInput& pen, const RECT& area, TimePoint now) {
    std::lock_guard lock(mutex_);
    if (closing_ || !backend_) return false;
    ++stats_.frames;
    if (!areaInsideDesktop(area)) return false;
    const auto at = touchInputPoint(pen.x, pen.y, area);
    if (!at) return false;
    switch (pen.phase) {
      case PenPhase::hover: case PenPhase::down:
        if (place_ == Place::down) { ++stats_.lostLifts; giveUpLocked(); place_ = Place::away; }
        break;
      case PenPhase::move: case PenPhase::up: if (place_ != Place::down) return true; break;
      case PenPhase::out: case PenPhase::cancel: if (place_ == Place::away) return true; break;
    }
    if (!opened_) {
      // Not at once after Windows refused a pen that was not down: where the
      // refusal stays (a window this process may not reach) every frame would
      // make a device and destroy it again.
      if (refusedAt_ && now - *refusedAt_ < penDeviceRest) return false;
      refusedAt_.reset();
      if (!backend_.open()) { stats_.lastError = GetLastError(); ++stats_.failures; return false; }
      opened_ = true;
    }
    // A pen that comes back is another one as far as this knows: nothing of
    // the last one's pressure or lean goes with it.
    if (place_ == Place::away) { pressure_.reset(); tilt_.reset(); }
    lastClient_ = now;
    const bool wasDown = place_ == Place::down;
    switch (pen.phase) {
      case PenPhase::hover:
        take(pen, *at);
        if (!inject(POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE, false, now)) return false;
        place_ = Place::hovering; break;
      case PenPhase::down:
        take(pen, *at);
        if (!inject(POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN, true, now)) return false;
        place_ = Place::down; ++stats_.strokes; break;
      case PenPhase::move:
        take(pen, *at);
        if (!inject(POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE, true, now)) return false;
        break;
      case PenPhase::up: {
        // An "up" at a new place is said as a movement first: the frame that
        // lifts the pen repeats the place of the one before it, as for touch.
        const bool moved = at_.x != at->x || at_.y != at->y;
        take(pen, *at);
        if (moved && !inject(POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE, true, now)) return false;
        if (!inject(POINTER_FLAG_INRANGE | POINTER_FLAG_UP, false, now)) return false;
        place_ = Place::hovering; break;
      }
      case PenPhase::out:
        take(pen, *at);
        if (wasDown && !inject(POINTER_FLAG_INRANGE | POINTER_FLAG_UP, false, now)) return false;
        if (!inject(POINTER_FLAG_UPDATE, false, now)) return false;
        place_ = Place::away; break;
      case PenPhase::cancel:
        // An abandoned stroke names no new place.
        releaseLocked(); break;
    }
    if (place_ != Place::away) startKeeperLocked();
    return true;
  }
  // Says the pen again when no frame was injected for a keep-alive period, and
  // takes it away after the hold limit without client frames. Called by the
  // keep-alive thread (or directly by tests).
  void tick(TimePoint now) {
    std::lock_guard lock(mutex_);
    if (place_ == Place::away) return;
    if (now - lastClient_ >= penHoldLimit) { releaseLocked(); return; }
    if (now - lastInjected_ < penKeepAlivePeriod) return;
    ++stats_.keepAlives;
    (void)inject(place_ == Place::down ? POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE : POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE, place_ == Place::down, now);
  }
  // Gives a stroke up and takes the pen out of range (input.reset and every stop path).
  void release() { std::lock_guard lock(mutex_); releaseLocked(); }
  Place place() { std::lock_guard lock(mutex_); return place_; }
  // When Windows was last told anything of this pen; long ago when it never was.
  TimePoint lastSaid() { std::lock_guard lock(mutex_); return lastInjected_; }
  bool held() { std::lock_guard lock(mutex_); return place_ == Place::down; }
  Stats stats() { std::lock_guard lock(mutex_); return stats_; }

 private:
  bool areaInsideDesktop(const RECT& area) const {
    if (int64_t(area.right) - area.left < 2 || int64_t(area.bottom) - area.top < 2 || !bounds_) return false;
    RECT desktop{};
    try { desktop = bounds_(); } catch (...) { return false; }
    return area.left >= desktop.left && area.top >= desktop.top && area.right <= desktop.right && area.bottom <= desktop.bottom;
  }
  // What the client last said of the pen. Pressure and tilt stay as they were
  // when a frame does not name them (a "still here" frame may name only the place).
  void take(const PenInput& pen, POINT at) {
    at_ = at; barrel_ = pen.barrel; eraser_ = pen.eraser;
    if (pen.pressure) pressure_ = UINT32(std::lround(*pen.pressure * 1024));
    if (pen.tiltX && pen.tiltY) tilt_ = POINT{LONG(std::lround(*pen.tiltX)), LONG(std::lround(*pen.tiltY))};
  }
  POINTER_PEN_INFO frame(DWORD flags, bool down) const {
    POINTER_PEN_INFO info{};
    info.pointerInfo.pointerType = PT_PEN;
    info.pointerInfo.pointerId = 0;
    info.pointerInfo.pointerFlags = flags;
    POINT origin{};
    try { origin = backend_.origin(); } catch (...) {}
    info.pointerInfo.ptPixelLocation = POINT{at_.x - origin.x, at_.y - origin.y};
    info.penFlags = PEN_FLAG_NONE;
    if (barrel_) info.penFlags |= PEN_FLAG_BARREL;
    if (eraser_) info.penFlags |= down ? PEN_FLAG_INVERTED | PEN_FLAG_ERASER : PEN_FLAG_INVERTED;
    info.penMask = PEN_MASK_NONE;
    // A pen that is down presses at least a little: a stroke whose first frame
    // says 0 (the screen had not measured it yet) would draw nothing.
    if (pressure_ && down) { info.penMask |= PEN_MASK_PRESSURE; info.pressure = std::clamp<UINT32>(*pressure_, 1, 1024); }
    if (tilt_) { info.penMask |= PEN_MASK_TILT_X | PEN_MASK_TILT_Y; info.tiltX = INT32(tilt_->x); info.tiltY = INT32(tilt_->y); }
    return info;
  }
  // One injection; ERROR_NOT_READY is tried again. Any other failure takes
  // the pen away and forgets it; a pen that was down is given up, or Windows
  // would lift it by itself half a second later, as a tap. The device goes
  // with it in either case: one that Windows no longer takes frames for (after
  // a display change, perhaps) would refuse every later frame too.
  bool inject(DWORD flags, bool down, TimePoint now) {
    const POINTER_PEN_INFO info = frame(flags, down);
    DWORD error = 0;
    for (int attempt = 0; attempt < 4; ++attempt) {
      ++stats_.injections;
      error = backend_.inject(info);
      if (error != ERROR_NOT_READY) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!error) { lastInjected_ = now; return true; }
    ++stats_.failures; stats_.lastError = error;
    if (place_ == Place::down) giveUpLocked();
    else if (error != ERROR_NOT_READY && opened_) { ++stats_.devicesDropped; try { backend_.drop(); } catch (...) {} opened_ = false; refusedAt_ = now; }
    place_ = Place::away;  // Windows refused it: nothing more is said of this pen
    return false;
  }
  // The device goes while its pen is down: Windows ends the stroke as a
  // cancelled one (no frame can say that). The next frame makes a new device.
  void giveUpLocked() {
    ++stats_.givenUp;
    try { backend_.drop(); } catch (...) {}
    opened_ = false; lastInjected_ = std::chrono::steady_clock::now();  // Windows says the cancelled lift itself
  }
  void releaseLocked() {
    if (place_ != Place::away && backend_ && opened_) {
      if (place_ == Place::down) giveUpLocked();
      // Best effort: after a desktop switch or a display change Windows has
      // taken the pen away already and may refuse this frame.
      else { ++stats_.injections; (void)backend_.inject(frame(POINTER_FLAG_UPDATE, false)); lastInjected_ = std::chrono::steady_clock::now(); }
    }
    place_ = Place::away;
  }
  void startKeeperLocked() {
    if (!automatic_ || closing_ || keeper_.joinable()) { wake_.notify_all(); return; }
    keeper_ = std::thread([this] {
      std::unique_lock lock(mutex_);
      while (!closing_) {
        wake_.wait(lock, [this] { return closing_ || place_ != Place::away; });
        if (closing_) break;
        if (wake_.wait_for(lock, penKeepAlivePeriod, [this] { return closing_; })) break;
        lock.unlock(); tick(std::chrono::steady_clock::now()); lock.lock();
      }
    });
  }
  PenInjectionBackend backend_; std::function<RECT()> bounds_; bool automatic_ = false;
  std::mutex mutex_; std::condition_variable wake_; std::thread keeper_; bool closing_ = false, opened_ = false;
  Place place_ = Place::away; POINT at_{}; bool barrel_ = false, eraser_ = false;
  std::optional<UINT32> pressure_; std::optional<POINT> tilt_;
  TimePoint lastInjected_{}, lastClient_{};
  std::optional<TimePoint> refusedAt_;
  Stats stats_;
};
}  // namespace host
