#pragma once
// What HeldPointer (held_pointer.hpp) asks of Windows: where the pointer is and what has moved it, the room an application
// gives it, whether it shows, the window in front, and the user's pointer options. Everything is read, nothing is changed. The process
// is per-monitor DPI aware, so every position is a pixel of the desktop.
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

#include "cursor_channel.hpp"  // cursor::extract, detail::monitorDpi
#include "held_pointer.hpp"

namespace host::held {

inline std::optional<Spot> windowsPointer() {
  POINT p{};
  if (!GetCursorPos(&p)) return std::nullopt;
  return Spot{p.x, p.y};
}
// The history of the pointer from an entry on, the newest first (Trail). Its places have 16 bits.
inline void windowsTrail(const Trail::Mark& from, std::vector<Trail::Mark>& out) {
  MOUSEMOVEPOINT wanted{from.at.x & 0xffff, from.at.y & 0xffff, from.tick, 0}, points[Trail::most];
  const int got = GetMouseMovePointsEx(sizeof(wanted), &wanted, points, int(Trail::most), GMMP_USE_DISPLAY_POINTS);
  const auto place = [](int value) { return int32_t(value > 32767 ? value - 65536 : value); };
  out.clear();
  for (int i = 0; i < got; ++i) out.push_back({{place(points[i].x), place(points[i].y)}, points[i].time});
}
// The whole desktop, or what an application holds the pointer in.
inline Room windowsRoom() {
  RECT r{};
  return GetClipCursor(&r) ? Room{r.left, r.top, r.right, r.bottom} : Room{};
}

// Nothing of the cursor would be drawn: every pixel transparent, none inverted.
inline bool blankCursor(const cursor::Shape& shape) {
  const size_t stride = cursor::maskStride(shape.width), used = (size_t(shape.width) + 7) / 8;
  for (size_t y = 0; y < shape.height; ++y) {
    for (size_t i = 0; i < used; ++i) {
      const uint8_t inside = i + 1 == used && shape.width % 8 ? uint8_t(0xffu << (8 - shape.width % 8)) : uint8_t(0xff);
      if ((shape.mask[y * stride + i] & inside) != inside) return false;
      if (shape.format == cursor::Format::monochrome && shape.mask[(size_t(shape.height) + y) * stride + i]) return false;
    }
  }
  for (const uint8_t value : shape.colour) if (value) return false;
  return true;
}
// Whether the desktop shows a cursor. Hidden means that an application hides it (none, or a picture without a pixel). A PC
// without a mouse shows none by itself, and pen or touch input puts it away for a moment: neither is an application's doing,
// nor is the moment after a pen in which Windows 11 has no picture for it yet (CursorShown).
class WindowsShown {
 public:
  bool operator()() { return rule_(reads(), GetTickCount64()); }

 private:
  CursorShown::Reads reads() {
    using Reads = CursorShown::Reads;
    CURSORINFO info{sizeof(info)};
    if (!GetCursorInfo(&info)) return Reads::unknown;
    if (info.flags & CURSOR_SUPPRESSED) return Reads::away;
    if (!GetSystemMetrics(SM_MOUSEPRESENT)) return Reads::unknown;
    if (!(info.flags & CURSOR_SHOWING) || !info.hCursor) return Reads::none;
    if (info.hCursor != handle_) {
      handle_ = info.hCursor;
      const auto shape = cursor::extract(info.hCursor);
      blank_ = shape && blankCursor(*shape);
    }
    return blank_ ? Reads::blank : Reads::picture;
  }
  CursorShown rule_;
  HCURSOR handle_ = nullptr;
  bool blank_ = false;
};

// The window in front, and whether it fills its screen, as a game does; the desktop itself is none that does. Windows knows both: nothing
// is asked of the window's program, nor who that is.
class WindowsFront {
 public:
  Front operator()() {
    const HWND window = GetForegroundWindow();
    const uint64_t now = GetTickCount64();
    if (window != window_ || now - atMs_ >= againMs) { window_ = window; atMs_ = now; full_ = window && fills(window); }
    return {uint64_t(uintptr_t(window)), full_};
  }

 private:
  static constexpr uint64_t againMs = 500;  // it may come to fill it later
  static bool fills(HWND window) {
    RECT r{};
    MONITORINFO screen{sizeof(screen)};
    wchar_t name[32]{};
    if (!GetWindowRect(window, &r) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &screen) || !GetClassNameW(window, name, int(std::size(name)))) return false;
    const RECT& all = screen.rcMonitor;
    return r.left <= all.left && r.top <= all.top && r.right >= all.right && r.bottom >= all.bottom && std::wcscmp(name, L"Progman") && std::wcscmp(name, L"WorkerW");
  }
  HWND window_ = nullptr;
  uint64_t atMs_ = 0;
  bool full_ = false;
};

// SmoothMouseXCurve, SmoothMouseYCurve: five numbers of 16.16 in eight bytes each.
inline std::optional<std::array<double, 5>> mouseCurve(HKEY root, const std::wstring& key, const wchar_t* name) {
  int64_t raw[5]{};
  DWORD size = sizeof(raw);
  if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_BINARY, nullptr, raw, &size) != ERROR_SUCCESS || size != sizeof(raw)) return std::nullopt;
  std::array<double, 5> out{};
  for (size_t i = 0; i < out.size(); ++i) out[i] = double(raw[i]) / 65536;
  return out;
}
// The pointer options of the person signed in here. The curve is the person's own (`sid`; empty: this process's user) and
// read once: Windows takes a changed one at the next sign-in.
class WindowsSettings {
 public:
  explicit WindowsSettings(const std::wstring& sid = {}) {
    const std::wstring key = (sid.empty() ? std::wstring() : sid + L"\\") + L"Control Panel\\Mouse";
    const HKEY root = sid.empty() ? HKEY_CURRENT_USER : HKEY_USERS;
    const auto x = mouseCurve(root, key, L"SmoothMouseXCurve"), y = mouseCurve(root, key, L"SmoothMouseYCurve");
    if (x && y) { read_.curveX = *x; read_.curveY = *y; }
  }
  Settings operator()() {
    int options[3]{}, speed = 0;
    if (SystemParametersInfoW(SPI_GETMOUSE, 0, options, 0)) read_.enhanced = options[2] != 0;
    if (SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &speed, 0) && speed >= 1 && speed <= 20) read_.speed = speed;
    POINT p{};
    if (GetCursorPos(&p)) if (const unsigned dpi = cursor::detail::monitorDpi(p)) read_.dpi = dpi;
    return read_;
  }

 private:
  Settings read_;
};

// Whether Windows has taken up a USB mouse as one of its own: it is among the devices of its raw input. Before that its
// driver reads the mouse already, and what it says is thrown away.
inline bool windowsLists(uint16_t vendor, uint16_t product) {
  UINT count = 0;
  if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) == UINT(-1) || !count) return false;
  std::vector<RAWINPUTDEVICELIST> devices(size_t(count) + 8);  // one may come meanwhile
  count = UINT(devices.size());
  const UINT got = GetRawInputDeviceList(devices.data(), &count, sizeof(RAWINPUTDEVICELIST));
  if (got == UINT(-1)) return false;
  wchar_t wanted[24]{};
  swprintf_s(wanted, L"VID_%04X&PID_%04X", vendor, product);
  for (UINT i = 0; i < got; ++i) {
    wchar_t name[260]{};
    UINT size = UINT(std::size(name)) - 1;
    if (devices[i].dwType != RIM_TYPEMOUSE || GetRawInputDeviceInfoW(devices[i].hDevice, RIDI_DEVICENAME, name, &size) == UINT(-1)) continue;
    for (wchar_t& c : name) c = wchar_t(towupper(c));
    if (std::wcsstr(name, wanted)) return true;
  }
  return false;
}

// Everything but the mouse itself: listed, report, nudge and tell are the caller's.
inline HeldPointer::Os windowsOs(const std::wstring& sid = {}) {
  HeldPointer::Os os;
  os.at = windowsPointer;
  os.trail = [trail = Trail(windowsTrail)](const Spot& at, std::vector<Spot>& told, size_t& on) mutable { return trail.look(at, told, on); };
  os.room = windowsRoom;
  os.shown = WindowsShown{};
  os.front = WindowsFront{};
  os.settings = WindowsSettings{sid};
  os.nowUs = [] {
    static const int64_t frequency = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return uint64_t(c.QuadPart / frequency * 1000000 + c.QuadPart % frequency * 1000000 / frequency);
  };
  // Only a button that waits for its place asks for this, and for a millisecond or two: no timer is that fine.
  os.pause = [](uint32_t us) {
    LARGE_INTEGER f, from, c;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&from);
    do { YieldProcessor(); QueryPerformanceCounter(&c); } while ((c.QuadPart - from.QuadPart) * 1000000 < int64_t(us) * f.QuadPart);
  };
  return os;
}

}  // namespace host::held
