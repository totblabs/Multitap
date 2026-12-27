#pragma once

// opening-picture-v1: what the app's window shows from the moment it is made
// until Flutter's first frame.
//
// Flutter compiles every shader it has when its engine is made: 1 to 2 s of
// all processors, longer on a slow PC, while the thread that owns the window
// waits. The window used to stay hidden until all of that was over, so a
// double click on the icon was answered by nothing. Now it is there at once
// in the app's own background with its icon. Both are painted before the
// engine is made, and nothing has to be painted again while the thread waits.
//
// It is a child window over the Flutter view: the view may paint underneath
// from its first frame on, and only then is this one taken away.

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace multitap {

// "theme" of %LOCALAPPDATA%\Multitap\appearance.json, as appearance_settings.dart
// reads it: light only when it says so.
inline bool ParseDarkAppearance(const std::string& text) {
  const auto key = text.find("\"theme\"");
  if (key == std::string::npos) return true;
  const auto colon = text.find_first_not_of(" \t\r\n", key + 7);
  if (colon == std::string::npos || text[colon] != ':') return true;
  const auto value = text.find_first_not_of(" \t\r\n", colon + 1);
  return value == std::string::npos || text.compare(value, 7, "\"light\"") != 0;
}

inline bool ReadDarkAppearance() {
  wchar_t* local = nullptr;
  size_t length = 0;
  if (_wdupenv_s(&local, &length, L"LOCALAPPDATA") != 0 || !local) return true;
  const std::wstring path = std::wstring(local) + L"\\Multitap\\appearance.json";
  free(local);
  std::ifstream in(path, std::ios::binary);
  if (!in) return true;
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return text.size() >= 65536 || ParseDarkAppearance(text);
}

// AppPalette.canvas (app_palette.dart); the caption has the same dark colour.
inline COLORREF OpeningColour(bool dark) { return dark ? RGB(14, 20, 24) : RGB(243, 245, 246); }

// The app's icon at [size] on [ground], as rows of 0x00RRGGBB from the top; empty when there is no such icon. Shrunk from
// the next larger picture in the icon by the area each point covers: Windows' own scaling leaves steps along its edges.
inline std::vector<uint32_t> OpeningIcon(HINSTANCE module, WORD id, int size, COLORREF ground) {
  int from = 64;
  while (from < size && from < 256) from *= 2;
  if (size <= 0 || size > from) return {};
  const auto icon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(id), IMAGE_ICON, from, from, LR_DEFAULTCOLOR));
  if (!icon) return {};
  std::vector<uint32_t> source(static_cast<size_t>(from) * from);
  ICONINFO info{};
  int rows = 0;
  if (GetIconInfo(icon, &info)) {
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), from, -from, 1, 32, BI_RGB};
    if (const HDC screen = info.hbmColor ? GetDC(nullptr) : nullptr) {
      rows = GetDIBits(screen, info.hbmColor, 0, from, source.data(), &format, DIB_RGB_COLORS);
      ReleaseDC(nullptr, screen);
    }
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
  }
  DestroyIcon(icon);
  if (rows != from) return {};
  const double under[3] = {double(GetBValue(ground)), double(GetGValue(ground)), double(GetRValue(ground))};
  const double step = double(from) / size;
  std::vector<uint32_t> out(static_cast<size_t>(size) * size);
  for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
    const double left = x * step, right = left + step, top = y * step, bottom = top + step;
    double sum[3]{}, cover = 0;
    for (int sy = int(top); sy < from && sy < bottom; ++sy) for (int sx = int(left); sx < from && sx < right; ++sx) {
      const double part = (std::min(right, sx + 1.0) - std::max(left, double(sx))) * (std::min(bottom, sy + 1.0) - std::max(top, double(sy)));
      const uint32_t point = source[static_cast<size_t>(sy) * from + sx];
      const double alpha = part * (point >> 24) / 255;
      for (int c = 0; c < 3; ++c) sum[c] += alpha * ((point >> (8 * c)) & 255);
      cover += alpha;
    }
    uint32_t value = 0;
    for (int c = 0; c < 3; ++c) value |= uint32_t(std::min(255.0, (sum[c] + (step * step - cover) * under[c]) / (step * step) + .5)) << (8 * c);
    out[static_cast<size_t>(y) * size + x] = value;
  }
  return out;
}

class OpeningPicture {
 public:
  static constexpr wchar_t kClass[] = L"MULTITAP_OPENING_PICTURE";
  static constexpr int kIconSize = 64;  // at 96 dpi; 64 and 128 are pictures of their own in the icon

  OpeningPicture() = default;
  ~OpeningPicture() { Remove(); }
  OpeningPicture(const OpeningPicture&) = delete;
  OpeningPicture& operator=(const OpeningPicture&) = delete;

  // Over all of [owner]'s inside. Without it the window opens as empty as
  // before, so a failure is only returned.
  bool Show(HWND owner, bool dark, WORD icon) {
    Remove();
    if (!owner || !Register()) return false;
    owner_ = owner;
    dark_ = dark;
    icon_ = icon;
    RECT inside{};
    GetClientRect(owner, &inside);
    // Disabled: what is pressed here goes to nobody, and never takes the focus.
    window_ = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kClass, L"", WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS,
        0, 0, inside.right, inside.bottom, owner, nullptr, GetModuleHandleW(nullptr), this);
    return window_ != nullptr;
  }

  // The owner has another size (it was put where it was, or made full size).
  void Fit() {
    if (!window_) return;
    RECT inside{};
    GetClientRect(owner_, &inside);
    SetWindowPos(window_, HWND_TOP, 0, 0, inside.right, inside.bottom, SWP_NOACTIVATE);
  }

  // On the screen now, before the thread that would answer WM_PAINT is busy.
  void Paint() {
    if (window_) RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    GdiFlush();
  }

  // Whether there was one to take away.
  bool Remove() {
    const HWND window = window_;
    window_ = nullptr;
    if (window) DestroyWindow(window);
    return window != nullptr;
  }

  bool shown() const { return window_ != nullptr; }
  HWND window() const { return window_; }

 private:
  static bool Register() {
    WNDCLASSW window_class{};
    if (GetClassInfoW(GetModuleHandleW(nullptr), kClass, &window_class)) return true;
    window_class = {};
    window_class.lpszClassName = kClass;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = Proc;
    return RegisterClassW(&window_class) != 0;
  }

  static LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
      const auto* made = reinterpret_cast<CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(made->lpCreateParams));
    }
    auto* that = reinterpret_cast<OpeningPicture*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
      case WM_ERASEBKGND: return 1;
      case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        if (dc && that) that->Draw(window, dc);
        EndPaint(window, &paint);
        return 0;
      }
      case WM_PRINTCLIENT:
        if (that) that->Draw(window, reinterpret_cast<HDC>(wparam));
        return 0;
      case WM_NCDESTROY:
        // Taken away with the owner.
        if (that && that->window_ == window) that->window_ = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }

  void Draw(HWND window, HDC dc) {
    RECT inside{};
    GetClientRect(window, &inside);
    const HBRUSH ground = CreateSolidBrush(OpeningColour(dark_));
    FillRect(dc, &inside, ground);
    DeleteObject(ground);
    const int size = std::min(256, MulDiv(kIconSize, static_cast<int>(std::max(96u, GetDpiForWindow(window))), 96));
    if (inside.right < size || inside.bottom < size) return;
    const auto icon = OpeningIcon(GetModuleHandleW(nullptr), icon_, size, OpeningColour(dark_));
    if (icon.empty()) return;
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    SetDIBitsToDevice(dc, (inside.right - size) / 2, (inside.bottom - size) / 2, size, size, 0, 0, 0, size, icon.data(), &format, DIB_RGB_COLORS);
  }

  HWND owner_ = nullptr, window_ = nullptr;
  WORD icon_ = 0;
  bool dark_ = true;
};

}  // namespace multitap
