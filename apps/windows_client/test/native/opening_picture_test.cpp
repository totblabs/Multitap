// The picture of the app's window until Flutter's first frame (windows/runner/opening_picture.h): its colours and icon at
// every scale, over all of the window, gone when it is taken away; and which appearance is read from the user's file.
// No window is shown: the picture is drawn into memory.
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "opening_picture.h"

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

uint32_t Point(COLORREF c) { return uint32_t(GetRValue(c)) << 16 | uint32_t(GetGValue(c)) << 8 | GetBValue(c); }

// What the picture draws, as rows of 0x00RRGGBB from the top.
std::vector<uint32_t> Drawn(HWND window, int width, int height) {
  BITMAPINFO format{};
  format.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
  void* bits = nullptr;
  const HDC dc = CreateCompatibleDC(nullptr);
  const HBITMAP bitmap = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
  const HGDIOBJ old = SelectObject(dc, bitmap);
  SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
  GdiFlush();
  std::vector<uint32_t> out(static_cast<uint32_t*>(bits), static_cast<uint32_t*>(bits) + size_t(width) * height);
  for (auto& point : out) point &= 0xffffff;
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
  return out;
}

void Appearance() {
  using multitap::ParseDarkAppearance;
  Check(!ParseDarkAppearance(R"({"theme":"light","scene":"peaks"})"), "light when the file says so");
  Check(!ParseDarkAppearance("{ \"scene\" : \"peaks\",\r\n \"theme\" :\t\"light\" }"), "whatever stands between");
  Check(ParseDarkAppearance(R"({"theme":"dark","scene":"light"})"), "dark, and another value that says light");
  Check(ParseDarkAppearance("") && ParseDarkAppearance("{}") && ParseDarkAppearance(R"({"theme")") && ParseDarkAppearance(R"({"theme":)") &&
            ParseDarkAppearance(R"({"theme":"lig)") && ParseDarkAppearance(R"({"theme" "light"})"),
        "anything else is dark");
}

void Icon() {
  const auto module = GetModuleHandleW(nullptr);
  const COLORREF ground = multitap::OpeningColour(true);
  for (const int size : {64, 80, 96, 112, 128, 160, 192, 256}) {
    const auto icon = multitap::OpeningIcon(module, 101, size, ground);
    char what[64];
    std::snprintf(what, sizeof(what), "an icon of %d", size);
    Check(icon.size() == size_t(size) * size, what);
    if (icon.size() != size_t(size) * size) continue;
    // A rounded amber tile with a dark mark: the corners are the ground, its middle rows are amber at both sides.
    std::snprintf(what, sizeof(what), "%d: the corner is the ground", size);
    Check(icon[0] == Point(ground) && icon[size - 1] == Point(ground) && icon.back() == Point(ground), what);
    const uint32_t side = icon[size_t(size) / 2 * size + size / 10];
    std::snprintf(what, sizeof(what), "%d: amber at its side (%06x)", size, side);
    Check((side >> 16) > 200 && ((side >> 8) & 255) > 120 && (side & 255) < 120, what);
    size_t dark = 0;
    for (const auto point : icon) dark += (point >> 16) < 90 && point != Point(ground);
    std::snprintf(what, sizeof(what), "%d: the dark mark is on it", size);
    Check(dark > icon.size() / 20, what);
  }
  // Exactly as large as a picture in the icon: that picture, not a new one.
  const auto on_dark = multitap::OpeningIcon(module, 101, 128, ground), on_light = multitap::OpeningIcon(module, 101, 128, multitap::OpeningColour(false));
  Check(on_light.size() == on_dark.size() && on_light[0] == Point(multitap::OpeningColour(false)) && on_light[128 * 64 + 13] == on_dark[128 * 64 + 13],
        "the ground is seen only where the icon is not");
  Check(multitap::OpeningIcon(module, 102, 64, ground).empty() && multitap::OpeningIcon(module, 101, 0, ground).empty() &&
            multitap::OpeningIcon(module, 101, 257, ground).empty(),
        "no such icon or size: nothing");
}

void Picture() {
  WNDCLASSW window_class{};
  window_class.lpszClassName = L"MULTITAP_OPENING_PICTURE_TEST";
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.lpfnWndProc = DefWindowProcW;
  RegisterClassW(&window_class);
  const HWND owner = CreateWindowW(window_class.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 900, 700, nullptr, nullptr, window_class.hInstance, nullptr);
  const HWND view = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, owner, nullptr, window_class.hInstance, nullptr);
  const auto inside = [&] { RECT r{}; GetClientRect(owner, &r); return r; };
  const auto place = [&](HWND window) { RECT r{}; GetWindowRect(window, &r); MapWindowPoints(nullptr, owner, reinterpret_cast<POINT*>(&r), 2); return r; };
  const auto same = [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; };

  multitap::OpeningPicture picture;
  Check(!picture.shown() && !picture.Remove(), "nothing to take away before it is there");
  picture.Fit();
  picture.Paint();
  Check(!picture.Show(nullptr, true, 101), "without a window there is none");
  for (const bool dark : {true, false}) {
    Check(picture.Show(owner, dark, 101) && picture.shown(), "it is there");
    const HWND window = picture.window();
    Check(GetParent(window) == owner && (GetWindowLongW(window, GWL_STYLE) & (WS_VISIBLE | WS_DISABLED)) == (WS_VISIBLE | WS_DISABLED), "inside the window, not to be pressed");
    Check(same(place(window), inside()), "over all of its inside");
    const RECT size = inside();
    const auto drawn = Drawn(window, size.right, size.bottom);
    const uint32_t ground = Point(multitap::OpeningColour(dark));
    const int icon = std::min(256, MulDiv(multitap::OpeningPicture::kIconSize, int(GetDpiForWindow(window)), 96)), left = (size.right - icon) / 2, top = (size.bottom - icon) / 2;
    bool outside = true;
    size_t inside_icon = 0;
    for (int y = 0; y < size.bottom; ++y) for (int x = 0; x < size.right; ++x) {
      const bool on = x >= left && x < left + icon && y >= top && y < top + icon;
      if (drawn[size_t(y) * size.right + x] == ground) continue;
      if (on) ++inside_icon; else outside = false;
    }
    Check(outside, "the app's background everywhere else");
    Check(inside_icon > size_t(icon) * icon * 3 / 4, "the icon in the middle");
    Check(ground == (dark ? 0x0e1418u : 0xf3f5f6u), "the colours of app_palette.dart");
  }
  // The view arrives above it, as Flutter's does, and the window gets another size.
  SetWindowPos(view, HWND_TOP, 0, 0, 500, 500, 0);
  Check(GetTopWindow(owner) == view, "a view that came later is above");
  SetWindowPos(owner, nullptr, 0, 0, 1200, 640, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  picture.Fit();
  Check(GetTopWindow(owner) == picture.window() && same(place(picture.window()), inside()), "above it again, and as large as the window now is");
  SetWindowPos(owner, nullptr, 0, 0, 60, 60, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  picture.Fit();
  const RECT little = inside();
  if (little.right > 0 && little.bottom > 0) {
    const auto drawn = Drawn(picture.window(), little.right, little.bottom);
    Check(std::all_of(drawn.begin(), drawn.end(), [](uint32_t point) { return point == 0xf3f5f6u; }), "too small for the icon: only the background");
  }
  const HWND last = picture.window();
  Check(picture.Remove() && !IsWindow(last) && !picture.shown() && !picture.Remove(), "taken away once");
  Check(GetTopWindow(owner) == view, "the view is left");
  Check(picture.Show(owner, true, 101), "and it can come again");
  DestroyWindow(owner);
  Check(!picture.shown() && !picture.Remove(), "gone with its window");
}

void File() {
  // The file of a user folder made for this.
  wchar_t folder[MAX_PATH]{}, name[MAX_PATH]{};
  GetTempPathW(MAX_PATH, folder);
  swprintf_s(name, L"%lsmultitap-opening-%lu", folder, GetCurrentProcessId());
  const std::wstring root = name, inner = root + L"\\Multitap", file = inner + L"\\appearance.json";
  CreateDirectoryW(root.c_str(), nullptr);
  _wputenv_s(L"LOCALAPPDATA", root.c_str());
  Check(multitap::ReadDarkAppearance(), "no file yet: dark");
  CreateDirectoryW(inner.c_str(), nullptr);
  const auto write = [&](const std::string& text) { std::ofstream(file, std::ios::binary | std::ios::trunc) << text; };
  write(R"({"theme":"light","scene":"peaks"})");
  Check(!multitap::ReadDarkAppearance(), "the user's file: light");
  write(R"({"theme":"dark","scene":"peaks"})");
  Check(multitap::ReadDarkAppearance(), "the user's file: dark");
  DeleteFileW(file.c_str());
  RemoveDirectoryW(inner.c_str());
  RemoveDirectoryW(root.c_str());
}
}  // namespace

int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  Appearance();
  Icon();
  Picture();
  File();
  std::printf("opening_picture: %d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
