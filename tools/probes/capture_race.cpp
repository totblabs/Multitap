// When does asking Windows for a monitor's capture item take two seconds? Asks, lets go, waits a little, asks again.
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <windows.graphics.capture.interop.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>
using namespace winrt::Windows::Graphics::Capture;
using Clock = std::chrono::steady_clock;
double ms(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
struct Service { std::wstring name; SC_HANDLE handle = nullptr; };
Service find() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE); std::vector<BYTE> bytes(250000); DWORD needed = 0, number = 0, resume = 0;
  EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_TYPE_ALL, SERVICE_STATE_ALL, bytes.data(), DWORD(bytes.size()), &needed, &number, &resume, nullptr);
  const auto* rows = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(bytes.data());
  for (DWORD at = 0; at < number; ++at) if (std::wstring_view(rows[at].lpServiceName).starts_with(L"CaptureService_")) { Service s{rows[at].lpServiceName}; s.handle = OpenServiceW(manager, s.name.c_str(), SERVICE_QUERY_STATUS); return s; }
  return {};
}
DWORD state(const Service& s) { SERVICE_STATUS status{}; return s.handle && QueryServiceStatus(s.handle, &status) ? status.dwCurrentState : 0; }
int main(int argc, char** argv) {
  winrt::init_apartment(); const int rounds = argc > 1 ? std::atoi(argv[1]) : 200; const bool settle = argc > 2;
  const auto service = find(); std::printf("service %ls state %lu\n", service.name.c_str(), state(service));
  const auto factory = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
  const auto ask = [&] { GraphicsCaptureItem item{nullptr}; const HRESULT hr = factory->CreateForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), winrt::guid_of<GraphicsCaptureItem>(), winrt::put_abi(item)); if (FAILED(hr)) std::printf("ask 0x%08lx\n", (unsigned long)hr); return item; };
  std::map<DWORD, std::vector<double>> took; std::srand(GetTickCount());
  { const auto at = Clock::now(); auto item = ask(); std::printf("first %.1f ms, state %lu\n", ms(at), state(service)); item = nullptr; const auto down = Clock::now(); DWORD was = state(service); std::printf("let go: state %lu\n", was);
    while (ms(down) < 3000) { const DWORD now = state(service); if (now != was) { std::printf("  %.1f ms after: state %lu\n", ms(down), now); was = now; if (now == 1) break; } Sleep(0); } }
  for (int n = 0; n < rounds; ++n) {
    { auto item = ask(); } const int wait = std::rand() % 60; const auto at0 = Clock::now(); while (ms(at0) < wait) Sleep(0);
    if (settle) { const auto from = Clock::now(); while (state(service) == SERVICE_STOP_PENDING && ms(from) < 1000) Sleep(1); }
    const DWORD was = state(service); const auto at = Clock::now(); auto item = ask(); const double t = ms(at); took[was].push_back(t); if (t > 500) std::printf("round %d: waited %d ms, state %lu, ask %.0f ms\n", n, wait, was, t);
  }
  for (auto& [was, list] : took) { std::sort(list.begin(), list.end()); std::printf("state %lu: %zu asks, median %.1f, 95 %% %.1f, most %.1f ms\n", was, list.size(), list[list.size() / 2], list[list.size() * 95 / 100], list.back()); }
}
