// Where a remote window opens (windows/runner/session_place.h): which
// remembered places still hold on the monitors of today, what counts as the
// user's own doing, and the value in the registry (a key of the test's own).
#include <windows.h>

#include <cstdio>
#include <string>

#include "session_place.h"

namespace place = multitap::session_place;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}
bool Is(const std::optional<RECT>& r, LONG left, LONG top, LONG right, LONG bottom) {
  return r && r->left == left && r->top == top && r->right == right && r->bottom == bottom;
}
place::Place At(LONG left, LONG top, LONG right, LONG bottom, RECT work = {0, 0, 5120, 1392}, UINT dpi = 120) {
  return {{left, top, right, bottom}, work, dpi};
}

void Frames() {
  const RECT wide{0, 0, 5120, 1392};
  // A half of a wide monitor as Windows snaps it: its invisible edges reach over the work area's.
  Check(Is(place::Frame(At(-9, 0, 2569, 1401), wide, 120), -9, 0, 2569, 1401), "the same monitor: exactly the same frame");
  Check(Is(place::Frame(At(2551, 0, 5129, 1401), wide, 120), 2551, 0, 5129, 1401), "the right half too");
  Check(!place::Frame(At(5040, 100, 7000, 1100), wide, 120), "a caption with nothing left to hold: not there");
  Check(!place::Frame(At(100, 1380, 1700, 2300), wide, 120), "a caption below the taskbar: not there");
  Check(!place::Frame(At(100, -300, 1700, 900), wide, 120), "a caption above the screen: not there");
  Check(place::Frame(At(-1500, 100, 400, 1100), wide, 120).has_value(), "mostly outside, as the user left it");
  // The same spot on a smaller monitor, and another scale.
  Check(Is(place::Frame(At(2551, 0, 5129, 1401), {0, 0, 1920, 1032}, 96), 0, 0, 1920, 1032), "a small monitor: inside its work area");
  Check(Is(place::Frame(At(300, 100, 1500, 900), {0, 0, 5120, 1392}, 96), 300, 100, 1260, 740), "a smaller scale: the same size for the eye");
  Check(Is(place::Frame(At(-1800, 200, -600, 1000, {-1920, 0, 0, 1080}, 96), {-1920, 40, 0, 1080}, 96), -1800, 200, -600, 1000), "a monitor left of the first one, its taskbar moved to the top");
  Check(!place::Frame(At(0, 0, 40, 40), wide, 120) && !place::Frame(At(0, 0, 900, 700), {0, 0, 0, 0}, 120) && !place::Frame(At(0, 0, 900, 700), wide, 0), "nonsense: not there");
}

void Keeping() {
  {
    place::Keeper keeper;
    Check(!keeper.Take(), "a window that never showed keeps nothing");
    keeper.Moved(At(300, 100, 1500, 900));
    Check(!keeper.Take(), "a window left where it opened keeps nothing");
    keeper.Moved(At(-9, 0, 2569, 1401));
    const auto first = keeper.Take();
    Check(first && first->frame.right == 2569, "snapped with the keyboard: kept when it closes");
    Check(!keeper.Take(), "once");
    keeper.Moved(At(0, 0, 900, 700));
    keeper.Moved(At(-9, 0, 2569, 1401));
    Check(!keeper.Take(), "moved and put back: nothing new");
  }
  {
    place::Keeper keeper;
    keeper.Moved(At(-9, 0, 2569, 1401));
    keeper.DisplaysChanged();
    keeper.Moved(At(0, 0, 1024, 768, {0, 0, 1024, 728}, 96));
    Check(!keeper.Take(), "a monitor went to sleep and Windows moved the window: not the user's doing");
    keeper.Placed();
    Check(keeper.Take().has_value(), "moved by the user afterwards: kept again");
  }
}

// Real windows, on a desktop of the test's own: nothing of them is seen.
void Windows() {
  const std::wstring name = L"MultitapPlaceTest" + std::to_wstring(GetCurrentProcessId());
  const HDESK own = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  Check(own && SetThreadDesktop(own), "a desktop of its own");
  if (!own) return;
  WNDCLASSW type{};
  type.lpfnWndProc = DefWindowProcW;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"MultitapPlaceTest";
  RegisterClassW(&type);
  const HWND window = CreateWindowExW(0, type.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 120, 90, 700, 500, nullptr, nullptr, type.hInstance, nullptr);
  Check(window && !place::Now(window), "a hidden window stands nowhere");
  ShowWindow(window, SW_SHOWNORMAL);
  const auto plain = place::Now(window);
  Check(plain && plain->frame.left == 120 && plain->frame.top == 90 && plain->frame.right == 820 && plain->frame.bottom == 590, "a plain window: where it is");
  ShowWindow(window, SW_MAXIMIZE);
  const auto maximized = place::Now(window);
  Check(IsZoomed(window) && maximized && EqualRect(&maximized->frame, &plain->frame) && EqualRect(&maximized->work, &plain->work) && maximized->dpi == plain->dpi, "a maximized one: where it goes back to");
  // As a drag to the top edge: it passes other places and is maximized there.
  place::Keeper keeper;
  keeper.Moved(*plain);
  keeper.Moved(At(130, -30, 830, 470));
  keeper.Placed();
  keeper.Moved(*maximized);
  Check(!keeper.Take(), "dragged to the top edge: still the place from before the drag");
  ShowWindow(window, SW_MINIMIZE);
  Check(!place::Now(window), "a minimized one stands nowhere");
  ShowWindow(window, SW_RESTORE);
  ShowWindow(window, SW_SHOWNORMAL);
  SetWindowLongPtrW(window, GWL_STYLE, GetWindowLongPtrW(window, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW);
  Check(!place::Now(window), "nor does a full screen one");
  DestroyWindow(window);
}

void Registry() {
  const std::wstring own = L"Software\\MultitapSessionPlaceTest" + std::to_wstring(GetCurrentProcessId());
  const std::string a = "https://one.example|pve-101", b = "https://one.example|pve-102";
  Check(!place::Load(a, own.c_str()), "nothing is known at first");
  Check(place::Save(a, At(-9, 0, 2569, 1401), own.c_str()) && place::Save(b, At(2551, 0, 5129, 1401), own.c_str()), "saved");
  const auto back = place::Load(a, own.c_str());
  Check(back && back->frame.left == -9 && back->frame.bottom == 1401 && back->work.right == 5120 && back->dpi == 120, "read back");
  Check(place::Save(a, At(0, 0, 900, 700), own.c_str()) && place::Load(a, own.c_str())->frame.right == 900, "the later place replaces the earlier");
  Check(place::Load(b, own.c_str())->frame.left == 2551, "each desktop has its own");
  Check(!place::Save(a, At(0, 0, 20, 20), own.c_str()) && place::Load(a, own.c_str())->frame.right == 900, "nonsense is not saved");
  const DWORD other = 7;
  RegSetKeyValueW(HKEY_CURRENT_USER, own.c_str(), place::ValueName(b).c_str(), REG_DWORD, &other, sizeof(other));
  Check(!place::Load(b, own.c_str()), "a value of another kind is not a place");
  place::Stored later{};
  later.version = 2;
  RegSetKeyValueW(HKEY_CURRENT_USER, own.c_str(), place::ValueName(b).c_str(), REG_BINARY, &later, sizeof(later));
  Check(!place::Load(b, own.c_str()), "nor one of another version");
  Check(place::ValueName(a).size() == 16 && place::ValueName(a) != place::ValueName(b) && place::ValueName(a).find(L"pve") == std::wstring::npos, "the name says nothing of the desktop");
  for (int i = 0; i < 300; ++i) place::Save("https://one.example|pve-" + std::to_string(1000 + i), At(0, 0, 900, 700), own.c_str());
  HKEY key = nullptr;
  DWORD values = 0;
  RegOpenKeyExW(HKEY_CURRENT_USER, own.c_str(), 0, KEY_QUERY_VALUE, &key);
  RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  Check(values == place::kMost && place::Save(a, At(1, 1, 901, 701), own.c_str()), "a full key stays at its limit and still follows the desktops it knows");
  RegDeleteTreeW(HKEY_CURRENT_USER, own.c_str());
}
// A local PC that became a VM has a new id: its window opens where the old one's was left.
void Carrying() {
  const std::wstring own = L"Software\\MultitapSessionPlaceTest" + std::to_wstring(GetCurrentProcessId()) + L"c";
  const std::string pc = "https://one.example|pc-00000000-0000-4000-8000-000000000001", vm = "https://one.example|pve-10000000101";
  Check(!place::Carried(vm, pc, own.c_str()) && !place::Load(vm, own.c_str()), "nothing was left under either: nothing is made up");
  place::Save(pc, At(-9, 0, 2569, 1401), own.c_str());
  Check(!place::Carried(vm, "", own.c_str()) && !place::Load(vm, own.c_str()), "a desktop that never had another id takes nothing over");
  const auto first = place::Carried(vm, pc, own.c_str());
  Check(first && first->frame.left == -9 && first->frame.bottom == 1401 && first->dpi == 120, "the first window of the new id: the place of the old one");
  const auto copy = place::Load(vm, own.c_str()), old = place::Load(pc, own.c_str());
  Check(copy && copy->frame.left == -9 && old && old->frame.left == -9, "copied: both have it, for a server that lists the old id again");
  place::Save(vm, At(300, 100, 1500, 900), own.c_str());
  place::Save(pc, At(0, 0, 900, 700), own.c_str());
  Check(Is(place::Carried(vm, pc, own.c_str())->frame, 300, 100, 1500, 900), "a place of its own stays, whatever the old one says");
  Check(place::Load(pc, own.c_str())->frame.right == 900, "and the old one stays as it is");
  Check(place::Carried(pc, pc, own.c_str())->frame.right == 900, "the same key twice: its own place");
  RegDeleteTreeW(HKEY_CURRENT_USER, own.c_str());
}
void Names() {
  const auto named = place::Named("https://one.example:8443|pve-205");
  Check(named && named->first == "https://one.example:8443" && named->second == "pve-205", "a key names its server and its desktop");
  const auto piped = place::Named("https://one.example/a|b|pc-6f.b_0");
  Check(piped && piped->first == "https://one.example/a|b" && piped->second == "pc-6f.b_0", "the desktop is what follows the last bar");
  Check(!place::Named("pve-205") && !place::Named("|pve-205") && !place::Named("https://one.example|"), "a text without both is no key");
  Check(!place::Named("https://one.example|pve 205") && !place::Named("https://one.example|pve:205") &&
            !place::Named("https://one.example|" + std::string(129, 'a')),
        "nor one whose desktop is no desktop id");
  Check(place::Named("https://one.example|" + std::string(128, 'a')).has_value(), "the longest desktop id");
}
}  // namespace

int main() {
  Names();
  Frames();
  Keeping();
  Registry();
  Carrying();
  Windows();
  std::printf("session_place: %d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
