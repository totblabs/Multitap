// A display change, then a capture request: how long does Windows take, and what becomes of an item held since before?
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <windows.graphics.capture.interop.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <thread>
#include <vector>
using namespace winrt::Windows::Graphics::Capture;
using Clock = std::chrono::steady_clock;
double ms(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
SC_HANDLE service() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE); std::vector<BYTE> bytes(250000); DWORD needed = 0, number = 0, resume = 0;
  EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_TYPE_ALL, SERVICE_STATE_ALL, bytes.data(), DWORD(bytes.size()), &needed, &number, &resume, nullptr);
  const auto* rows = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(bytes.data());
  for (DWORD at = 0; at < number; ++at) if (std::wstring_view(rows[at].lpServiceName).starts_with(L"CaptureService_")) return OpenServiceW(manager, rows[at].lpServiceName, SERVICE_QUERY_STATUS);
  return nullptr;
}
int main(int argc, char** argv) {
  winrt::init_apartment(); const int rounds = argc > 1 ? std::atoi(argv[1]) : 40; const SC_HANDLE handle = service();
  const auto state = [&] { SERVICE_STATUS status{}; return QueryServiceStatus(handle, &status) ? int(status.dwCurrentState) : 0; };
  const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
  const auto ask = [&](HRESULT& hr) { GraphicsCaptureItem item{nullptr}; hr = factory->CreateForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)); return item; };
  std::vector<std::pair<DWORD, DWORD>> modes; DEVMODEW mode{}; mode.dmSize = sizeof(mode);
  for (DWORD n = 0; EnumDisplaySettingsW(nullptr, n, &mode); ++n) if (mode.dmBitsPerPel == 32) { const std::pair<DWORD, DWORD> size{mode.dmPelsWidth, mode.dmPelsHeight}; if (std::find(modes.begin(), modes.end(), size) == modes.end()) modes.push_back(size); }
  std::printf("%zu modes\n", modes.size()); if (modes.size() < 2) return 0;
  for (const bool held : {false, true}) {
    std::vector<double> took; std::srand(7);
    for (int n = 0; n < rounds; ++n) {
      HRESULT hr = S_OK; std::atomic<bool> closed{false}; GraphicsCaptureItem before{nullptr}; if (held) { before = ask(hr); if (before) before.Closed([&](auto&&, auto&&) { closed = true; }); }
      const auto& size = modes[size_t(n) % modes.size()]; DEVMODEW next{}; next.dmSize = sizeof(next); next.dmPelsWidth = size.first; next.dmPelsHeight = size.second; next.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
      const int first = state(); const auto from = Clock::now(); LONG changed = 0; std::thread change([&] { changed = ChangeDisplaySettingsExW(nullptr, &next, nullptr, 0, nullptr); });
      const bool during = n % 2; if (!during) change.join(); else Sleep(DWORD(std::rand() % 40)); const double switched = ms(from); Sleep(DWORD(std::rand() % 30));
      const int was = state(); const auto at = Clock::now(); auto item = ask(hr); const double t = ms(at); took.push_back(t); if (change.joinable()) change.join();
      if (t > 300 || n < 4 || hr) std::printf("%s round %d: %lux%lu change %ld after %.0f ms, service %d -> %d, ask %.0f ms 0x%08lx, size %d, earlier item closed %d\n", held ? "held" : "free", n, size.first, size.second, changed, switched, first, was, t, (unsigned long)hr, item ? item.Size().Width : 0, int(closed));
    }
    std::sort(took.begin(), took.end()); std::printf("%s: %zu asks, median %.1f, 95 %% %.1f, most %.1f ms\n", held ? "held" : "free", took.size(), took[took.size() / 2], took[took.size() * 95 / 100], took.back());
  }
}
