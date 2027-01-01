#pragma once
// lock-stream-v1: what both the SYSTEM helper (lock_stream_entry.hpp) and the stream's worker ask of Windows: Windows' clock, how it is
// taken away; the primary display,
// drawn with GDI into a picture of the stream's size (that works on a locked desktop), and, for the service,
// whether the lock screen could be opened from afar at all.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <powrprof.h>
#include <versionhelpers.h>

#include <atomic>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "lock_stream.hpp"

#pragma comment(lib, "powrprof.lib")

namespace host::lockstream {

// The display may be off: Windows turns it on for input. A movement of the mouse does no more than that.
inline bool wakeDisplay() {
  INPUT move[2]{};
  move[0].type = move[1].type = INPUT_MOUSE;
  move[0].mi.dx = 1; move[1].mi.dx = -1;
  move[0].mi.dwFlags = move[1].mi.dwFlags = MOUSEEVENTF_MOVE;
  return SendInput(2, move, sizeof(INPUT)) == 2;
}
// Whether the display is off. Windows tells whoever asks to hear of it how it is now, at once and on a thread of its own; what it does not tell
// counts as on. What is told into lives as long as the process.
inline bool displayOff() {
  struct Told { HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr); std::atomic<DWORD> value{1}; };
  static Told* const told = new Told;
  static constexpr GUID display{0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};  // GUID_CONSOLE_DISPLAY_STATE
  if (!told->event) return false;
  ResetEvent(told->event);
  DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS to{[](PVOID, ULONG type, PVOID setting) -> ULONG {
    const auto* change = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (type != PBT_POWERSETTINGCHANGE || !change || change->DataLength < sizeof(DWORD)) return ERROR_SUCCESS;
    DWORD value = 1;
    std::memcpy(&value, change->Data, sizeof value);
    told->value = value;
    SetEvent(told->event);
    return ERROR_SUCCESS;
  }, nullptr};
  HPOWERNOTIFY held = nullptr;
  if (PowerSettingRegisterNotification(&display, DEVICE_NOTIFY_CALLBACK, &to, &held) != ERROR_SUCCESS) return false;
  const bool known = WaitForSingleObject(told->event, 500) == WAIT_OBJECT_0;
  (void)PowerSettingUnregisterNotification(held);
  return known && told->value == 0;
}
// What takes Windows' clock away: Ctrl does, within 155 ms and with the display off too (Windows 11 24H2, run 53064353312 of win11-qa).
// Never another key: Ctrl types nothing, and one Space on the lock screen itself signs an account without a password in.
inline bool pressCtrl() {
  INPUT key[2]{};
  key[0].type = key[1].type = INPUT_KEYBOARD;
  key[0].ki.wVk = key[1].ki.wVk = VK_CONTROL;
  key[0].ki.wScan = key[1].ki.wScan = WORD(MapVirtualKeyW(VK_CONTROL, MAPVK_VK_TO_VSC));
  key[1].ki.dwFlags = KEYEVENTF_KEYUP;
  return SendInput(2, key, sizeof(INPUT)) == 2;
}
// What is in front on this thread's desktop.
inline Front inFront() {
  DWORD id = 0;
  const HWND front = GetForegroundWindow();
  if (!front) return Front::nothing;
  if (!GetWindowThreadProcessId(front, &id) || !id) return Front::other;
  struct Process { HANDLE value; ~Process() { if (value) CloseHandle(value); } } process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id)};
  wchar_t image[MAX_PATH] = {}, windows[MAX_PATH] = {}, kind[64] = {};
  DWORD length = MAX_PATH;
  if (!process.value || !QueryFullProcessImageNameW(process.value, 0, image, &length) || !GetSystemWindowsDirectoryW(windows, MAX_PATH)) return Front::other;
  const auto is = [&](const wchar_t* path) { return _wcsicmp(image, (std::wstring(windows) + path).c_str()) == 0; };
  if (is(L"\\SystemApps\\Microsoft.LockApp_cw5n1h2txyewy\\LockApp.exe")) return Front::lockApp;
  return GetClassNameW(front, kind, 64) && wcscmp(kind, L"LockScreenControllerProxyWindow") == 0 && is(L"\\explorer.exe") ? Front::lockShell : Front::other;
}

// A bitmap in memory, 32 bits a pixel, rows from the top.
class Canvas {
 public:
  Canvas() = default;
  ~Canvas() { clear(); }
  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;
  bool size(int width, int height) {
    if (dc_ && width == width_ && height == height_) return true;
    clear();
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return false;
    bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits_), nullptr, 0);
    if (!bitmap_) { clear(); return false; }
    old_ = SelectObject(dc_, bitmap_);
    width_ = width; height_ = height;
    return true;
  }
  void black() { GdiFlush(); std::memset(bits_, 0, size_t(width_) * height_ * 4); }
  HDC dc() const { return dc_; }
  const uint8_t* bits() const { GdiFlush(); return bits_; }
  int width() const { return width_; }
  int height() const { return height_; }

 private:
  void clear() {
    if (old_) SelectObject(dc_, old_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr; bitmap_ = nullptr; old_ = nullptr; bits_ = nullptr; width_ = height_ = 0;
  }
  HDC dc_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ old_ = nullptr;
  uint8_t* bits_ = nullptr;
  int width_ = 0, height_ = 0;
};

// The primary display: Windows asks for the password there. No display at all is a monitor without a device.
inline bool primaryDisplay(RECT& area) {
  const HMONITOR monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFOEXW info{};
  info.cbSize = sizeof info;
  if (!monitor || !GetMonitorInfoW(monitor, &info) || _wcsicmp(info.szDevice, L"WinDisc") == 0) return false;
  area = info.rcMonitor;
  return area.right > area.left && area.bottom > area.top;
}

// Black all over (the fourth byte of a pixel is nobody's). Of an ordinary picture that is read to its first point of light.
inline bool blank(const uint8_t* bgra, size_t pixels) {
  for (size_t i = 0; i < pixels; ++i) {
    uint32_t pixel;
    std::memcpy(&pixel, bgra + i * 4, 4);
    if (pixel & 0xffffffu) return false;
  }
  return true;
}

class ScreenPicture {
 public:
  ScreenPicture(int width, int height) : width_(width), height_(height) {}
  // The primary display in a picture of the stream's size, its proportions kept. false: Windows gives none now.
  // pointing: the client moves the mouse. On a machine without one of its own Windows draws no pointer, and the
  // client, which was told that the picture carries it, would see none at all.
  // taken: where on the desktop that display lies.
  bool picture(std::vector<uint8_t>& out, bool pointing, RECT* taken = nullptr) {
    RECT area{};
    if (!primaryDisplay(area)) return false;
    if (taken) *taken = area;
    const int width = area.right - area.left, height = area.bottom - area.top;
    const bool same = width == width_ && height == height_;
    if (!whole_.size(width, height) || (!same && !scaled_.size(width_, height_))) return false;
    const HDC screen = GetDC(nullptr);
    if (!screen) return false;
    const BOOL read = BitBlt(whole_.dc(), 0, 0, width, height, screen, area.left, area.top, SRCCOPY);
    ReleaseDC(nullptr, screen);
    if (!read) return false;
    dark_ = blank(whole_.bits(), size_t(width) * height);
    pointer(area, pointing);
    if (!same) {
      const Fit to = fit(width, height, width_, height_);
      scaled_.black();
      SetStretchBltMode(scaled_.dc(), HALFTONE);
      SetBrushOrgEx(scaled_.dc(), 0, 0, nullptr);
      if (!StretchBlt(scaled_.dc(), to.x, to.y, to.width, to.height, whole_.dc(), 0, 0, width, height, SRCCOPY)) return false;
    }
    const uint8_t* bits = same ? whole_.bits() : scaled_.bits();
    out.assign(bits, bits + size_t(width_) * height_ * 4);
    return true;
  }

  // Nothing but black in the last one, its pointer aside: what Windows gives while the display is off (Windows 11 24H2, run 53064353312
  // of win11-qa).
  bool dark() const { return dark_; }

 private:
  void pointer(const RECT& area, bool pointing) {
    CURSORINFO info{};
    info.cbSize = sizeof info;
    if (!GetCursorInfo(&info)) return;
    HCURSOR cursor = info.flags & CURSOR_SHOWING ? info.hCursor : nullptr;
    if (!cursor && pointing) cursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!cursor) return;
    if (cursor != cursor_) {
      ICONINFO icon{};
      if (!GetIconInfo(cursor, &icon)) return;
      if (icon.hbmMask) DeleteObject(icon.hbmMask);
      if (icon.hbmColor) DeleteObject(icon.hbmColor);
      cursor_ = cursor; hot_ = {LONG(icon.xHotspot), LONG(icon.yHotspot)};
    }
    (void)DrawIconEx(whole_.dc(), info.ptScreenPos.x - area.left - hot_.x, info.ptScreenPos.y - area.top - hot_.y, cursor, 0, 0, 0, nullptr, DI_NORMAL);
  }
  const int width_, height_;
  Canvas whole_, scaled_;
  bool dark_ = false;
  HCURSOR cursor_ = nullptr;
  POINT hot_{};
};

inline bool needsSas() {
  const auto read = [](const wchar_t* key) -> std::optional<uint32_t> {
    DWORD value = 0, size = sizeof value;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DisableCAD", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return {};
    return value;
  };
  return asksForSas(read(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"), read(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon"), IsWindowsServer());
}

}  // namespace host::lockstream
