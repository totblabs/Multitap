#pragma once
// session-place-v1: a desktop's window opens again where its user left it, at
// the size it had. The stream then starts at that size too: the user neither
// arranges the windows anew nor waits while the desktop changes its size.
//
// Kept for this Windows user in the registry, one value for each desktop. Its
// name is a hash of the server and the desktop; it holds only pixels.
#include <windows.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace multitap::session_place {
constexpr wchar_t kKey[] = L"Software\\Multitap\\SessionWindows";
// Far more than one person's desktops; a full key only stops remembering new ones.
constexpr DWORD kMost = 256;

// Physical pixels of the whole desktop area. |work| and |dpi| are those of the
// monitor the window was on.
struct Place {
  RECT frame{}, work{};
  UINT dpi = 96;
};

inline bool Sane(const RECT& r) {
  constexpr LONG far_away = 1 << 20;
  return r.left > -far_away && r.top > -far_away && r.right < far_away && r.bottom < far_away &&
         r.right - r.left >= 100 && r.bottom - r.top >= 100;
}
inline bool Sane(const Place& p) { return Sane(p.frame) && Sane(p.work) && p.dpi >= 48 && p.dpi <= 960; }

// Where the window opens now. |work| and |dpi| are today's, of the monitor the
// remembered frame lies on. The same monitor as then: exactly the same frame,
// if its caption can still be taken with the mouse. Another arrangement or
// scale: the same size for the eye, moved inside that monitor.
inline std::optional<RECT> Frame(const Place& place, const RECT& work, UINT dpi) {
  if (!Sane(place) || !Sane(work) || dpi < 48 || dpi > 960) return std::nullopt;
  const RECT& f = place.frame;
  if (EqualRect(&work, &place.work) && dpi == place.dpi) {
    const LONG shown = std::min(f.right, work.right) - std::max(f.left, work.left), grip = MulDiv(140, dpi, 96);
    const bool caption = shown >= grip && f.top > work.top - LONG(MulDiv(16, dpi, 96)) && f.top < work.bottom - LONG(MulDiv(40, dpi, 96));
    return caption ? std::optional<RECT>(f) : std::nullopt;
  }
  const LONG width = std::min<LONG>(MulDiv(f.right - f.left, dpi, place.dpi), work.right - work.left);
  const LONG height = std::min<LONG>(MulDiv(f.bottom - f.top, dpi, place.dpi), work.bottom - work.top);
  const LONG x = std::clamp<LONG>(f.left, work.left, work.right - width), y = std::clamp<LONG>(f.top, work.top, work.bottom - height);
  return RECT{x, y, x + width, y + height};
}

// Where a window stands now; nothing when it is not a plain window on the
// screen (minimized, full screen, hidden). A maximized one answers with the
// place it goes back to: dragged to the top edge, that is where it was before
// the drag, and the places on the way there mean nothing.
inline std::optional<Place> Now(HWND window) {
  if (!window || !IsWindowVisible(window) || IsIconic(window) || (GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) return std::nullopt;
  Place now;
  MONITORINFO monitor{sizeof(monitor)};
  now.dpi = GetDpiForWindow(window);
  if (!IsZoomed(window)) {
    if (!GetWindowRect(window, &now.frame) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return std::nullopt;
  } else {
    WINDOWPLACEMENT placement{sizeof(placement)};
    if (!GetWindowPlacement(window, &placement)) return std::nullopt;
    now.frame = placement.rcNormalPosition;
    const HMONITOR on = MonitorFromRect(&now.frame, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(on, &monitor)) return std::nullopt;
    // Maximized on another monitor than the one it goes back to.
    UINT across = 0, down = 0;
    if (on != MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) && SUCCEEDED(GetDpiForMonitor(on, MDT_EFFECTIVE_DPI, &across, &down))) now.dpi = across;
    // Counted from the corner of the work area (a taskbar at the top or left).
    OffsetRect(&now.frame, monitor.rcWork.left - monitor.rcMonitor.left, monitor.rcWork.top - monitor.rcMonitor.top);
  }
  now.work = monitor.rcWork;
  return Sane(now) ? std::optional<Place>(now) : std::nullopt;
}

// The server and the desktop a window's key names ("<server origin>|<desktop id>", as the app's
// SessionWindows makes it); nothing for any other text. session-mode-v1 tells the launcher with it
// which desktop's window its user put in full screen.
inline std::optional<std::pair<std::string_view, std::string_view>> Named(std::string_view key) {
  const auto split = key.rfind('|');
  if (split == std::string_view::npos || split == 0) return std::nullopt;
  const auto desktop = key.substr(split + 1);
  if (desktop.empty() || desktop.size() > 128 || !std::all_of(desktop.begin(), desktop.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
      }))
    return std::nullopt;
  return std::make_pair(key.substr(0, split), desktop);
}

inline std::wstring ValueName(std::string_view key) {
  uint64_t hash = 14695981039346656037ull;
  for (const char c : key) hash = (hash ^ uint8_t(c)) * 1099511628211ull;
  wchar_t name[17];
  swprintf_s(name, L"%016llx", static_cast<unsigned long long>(hash));
  return name;
}

struct Stored {
  uint32_t version = 1, dpi = 96;
  RECT frame{}, work{};
};
static_assert(sizeof(Stored) == 40);

inline std::optional<Place> Load(std::string_view key, const wchar_t* store = kKey) {
  Stored value{};
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, store, ValueName(key).c_str(), RRF_RT_REG_BINARY, nullptr, &value, &size) != ERROR_SUCCESS ||
      size != sizeof(value) || value.version != 1)
    return std::nullopt;
  const Place place{value.frame, value.work, value.dpi};
  return Sane(place) ? std::optional<Place>(place) : std::nullopt;
}

inline bool Save(std::string_view key, const Place& place, const wchar_t* store = kKey) {
  if (!Sane(place)) return false;
  HKEY opened = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, store, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &opened, nullptr) != ERROR_SUCCESS) return false;
  const auto name = ValueName(key);
  DWORD count = 0;
  const bool room = RegQueryValueExW(opened, name.c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS ||
                    (RegQueryInfoKeyW(opened, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &count, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS && count < kMost);
  const Stored value{1, place.dpi, place.frame, place.work};
  const bool saved = room && RegSetValueExW(opened, name.c_str(), 0, REG_BINARY, reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
  RegCloseKey(opened);
  return saved;
}

// The place of a desktop whose id is a new one: a local PC that became a VM, or the way back. Until it has a
// place of its own it opens where the window under its former key was left. Copied, never moved: a server
// restored from a backup lists the old id again.
inline std::optional<Place> Carried(std::string_view key, std::string_view former, const wchar_t* store = kKey) {
  auto place = Load(key, store);
  if (place || former.empty()) return place;
  place = Load(former, store);
  if (place) Save(key, *place, store);
  return place;
}

// One window's place while it is open: what is worth keeping when it goes.
// Only what the user did counts. When monitors come and go (one that sleeps is
// gone for Windows) Windows moves windows by itself; from then on nothing is
// kept until the user moves or sizes the window again.
class Keeper {
 public:
  // Any move or size of the window (Now).
  void Moved(const Place& now) {
    if (!opened_) opened_ = now;
    now_ = now;
  }
  // The user let go of the window's edge or caption.
  void Placed() { unsure_ = false; }
  void DisplaysChanged() { unsure_ = true; }
  // What to save, if the user changed anything since it was opened or saved.
  std::optional<Place> Take() {
    if (unsure_ || !opened_ || !now_ || (EqualRect(&opened_->frame, &now_->frame) && opened_->dpi == now_->dpi)) return std::nullopt;
    opened_ = now_;
    return now_;
  }

 private:
  std::optional<Place> opened_, now_;
  bool unsure_ = false;
};
}  // namespace multitap::session_place
