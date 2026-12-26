// How a composition swap chain takes 60 pictures a second with one or two of them on the way, and how long each one needs to the screen.
#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <vector>
using Microsoft::WRL::ComPtr;
#define NEED(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED %s 0x%08lx line %d\n", #x, hr_, __LINE__); ExitProcess(2); } } while (0)
static double Freq() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }
static double Now() { LARGE_INTEGER c; QueryPerformanceCounter(&c); return double(c.QuadPart) / Freq(); }
static void Pump() { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
static double At(std::vector<double> v, double p) { if (v.empty()) return -1; std::sort(v.begin(), v.end()); return v[size_t(p * (v.size() - 1))]; }
static DWM_TIMING_INFO Dwm() { DWM_TIMING_INFO t{}; t.cbSize = sizeof(t); DwmGetCompositionTimingInfo(nullptr, &t); return t; }
int wmain() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); timeBeginPeriod(1);
  WNDCLASSW c{}; c.lpfnWndProc = DefWindowProcW; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"pace"; c.hbrBackground = HBRUSH(COLOR_WINDOW + 1); RegisterClassW(&c);
  DEVMODEW mode{}; mode.dmSize = sizeof(mode); EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode); const auto info = Dwm();
  printf("screen %lux%lu at %lu, the desktop refreshes at %.2f, composes at %.2f\n", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, double(info.rateRefresh.uiNumerator) / std::max(1u, info.rateRefresh.uiDenominator), double(info.rateCompose.uiNumerator) / std::max(1u, info.rateCompose.uiDenominator));
  const UINT W = 640, H = 400;
  HWND top = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"pace", L"pace", WS_POPUP | WS_VISIBLE, 100, 80, W, H, nullptr, nullptr, c.hInstance, nullptr); Pump();
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; NEED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
  ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> adapter; ComPtr<IDXGIFactory2> factory; NEED(device.As(&dxgi)); NEED(dxgi->GetAdapter(&adapter)); NEED(adapter->GetParent(IID_PPV_ARGS(&factory)));
  std::vector<uint32_t> picture(size_t(W) * H);
  struct Way { UINT latency, buffers, interval; }; const Way ways[] = {{1, 2, 1}, {1, 3, 1}, {2, 2, 1}, {2, 3, 1}, {1, 2, 0}, {2, 3, 0}};
  for (int round = 0; round < 2; ++round) for (const auto& way : ways) {
    ComPtr<IDXGISwapChain1> made; ComPtr<IDXGISwapChain2> chain; DXGI_SWAP_CHAIN_DESC1 d{}; d.Width = W; d.Height = H; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = way.buffers;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.AlphaMode = DXGI_ALPHA_MODE_IGNORE; d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    NEED(factory->CreateSwapChainForComposition(device.Get(), &d, nullptr, &made)); NEED(made.As(&chain)); NEED(chain->SetMaximumFrameLatency(way.latency)); HANDLE ready = chain->GetFrameLatencyWaitableObject();
    ComPtr<IDCompositionDevice> composition; NEED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))); ComPtr<IDCompositionTarget> target; NEED(composition->CreateTargetForHwnd(top, TRUE, &target)); ComPtr<IDCompositionVisual> root; NEED(composition->CreateVisual(&root));
    NEED(root->SetContent(chain.Get())); NEED(target->SetRoot(root.Get())); NEED(composition->Commit());
    // Pictures come at 60 a second for three seconds; at most three wait, the oldest is given up then.
    std::deque<double> waiting; std::map<UINT, double> came; std::vector<double> screen, call, turn; int sent = 0, shown = 0, lost = 0; bool may = false; double presented = 0; const double began = Now(); const auto first = Dwm();
    const auto look = [&] { DXGI_FRAME_STATISTICS s{}; if (SUCCEEDED(chain->GetFrameStatistics(&s)) && s.SyncQPCTime.QuadPart) { const auto it = came.find(s.PresentCount); if (it != came.end()) { screen.push_back((double(s.SyncQPCTime.QuadPart) / Freq() - it->second) * 1000); came.erase(came.begin(), std::next(it)); } } };
    while (Now() - began < 3) {
      while (sent < (Now() - began) * 60) { waiting.push_back(Now()); ++sent; if (waiting.size() > 3) { waiting.pop_front(); ++lost; } }
      if (!may && WaitForSingleObject(ready, 1) == WAIT_OBJECT_0) { may = true; if (presented > 0) turn.push_back((Now() - presented) * 1000); }
      look(); if (!may || waiting.empty()) { if (may) Sleep(1); continue; }
      const double at = Now(); ComPtr<ID3D11Texture2D> back; NEED(chain->GetBuffer(0, IID_PPV_ARGS(&back))); context->UpdateSubresource(back.Get(), 0, nullptr, picture.data(), W * 4, 0); back.Reset(); NEED(chain->Present(way.interval, 0));
      UINT id = 0; chain->GetLastPresentCount(&id); came[id] = waiting.front(); waiting.pop_front(); presented = at; call.push_back((Now() - at) * 1000); may = false; ++shown;
    }
    const auto last = Dwm(); const double wall = Now() - began;
    printf("latency %u, %u buffers, interval %u: %.1f a second shown, %d given up, the desktop composed %.1f a second; ready again after %.1f / %.1f ms, the call %.2f / %.2f, on the screen after %.1f / %.1f (%zu)\n", way.latency, way.buffers, way.interval, shown / wall, lost, double(last.cFrame - first.cFrame) / wall, At(turn, .5), At(turn, .9), At(call, .5), At(call, .9), At(screen, .5), At(screen, .9), screen.size());
    target->SetRoot(nullptr); composition->Commit(); CloseHandle(ready); Sleep(50);
  }
  return 0;
}
