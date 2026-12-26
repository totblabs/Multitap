// What one picture costs on a slow graphics path: through Flutter's way of drawing (4x multisampled window, resolve, window copy) and
// handed straight to Windows (a composition swap chain over the window, with a hole for what lies under it).
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_4.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
#define NEED(x) do { const HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED %s 0x%08lx line %d\n", #x, hr_, __LINE__); ExitProcess(2); } } while (0)
static double Now() { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return double(c.QuadPart) / double(f.QuadPart); }
static double Cpu(HANDLE process) { FILETIME a, b, k, u; if (!GetProcessTimes(process, &a, &b, &k, &u)) return -1; const auto n = [](FILETIME t) { return double((uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7; }; return n(k) + n(u); }
static HANDLE Dwm() { DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session); HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), found = nullptr; PROCESSENTRY32W e{sizeof(e)};
  for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) { DWORD its = 0; if (_wcsicmp(e.szExeFile, L"dwm.exe") == 0 && ProcessIdToSessionId(e.th32ProcessID, &its) && its == session) found = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID); }
  CloseHandle(s); return found; }
static void Pump() { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } }
static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM a, LPARAM b) { if (m == WM_PAINT) { PAINTSTRUCT p; HDC dc = BeginPaint(w, &p); RECT r; GetClientRect(w, &r); HBRUSH red = CreateSolidBrush(RGB(220, 20, 20)); FillRect(dc, &r, red); DeleteObject(red); EndPaint(w, &p); return 0; } return DefWindowProcW(w, m, a, b); }
static COLORREF Pixel(int x, int y) { HDC dc = GetDC(nullptr); const COLORREF c = GetPixel(dc, x, y); ReleaseDC(nullptr, dc); return c; }

int wmain(int argc, wchar_t** argv) {
  const bool warp = argc > 1 && !wcscmp(argv[1], L"warp"); const int seconds = argc > 2 ? _wtoi(argv[2]) : 5, fps = 60;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); timeBeginPeriod(1);
  WNDCLASSW c{}; c.lpfnWndProc = Proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"probe"; c.hCursor = LoadCursorW(nullptr, IDC_ARROW); RegisterClassW(&c);
  const int W = GetSystemMetrics(SM_CXSCREEN), H = GetSystemMetrics(SM_CYSCREEN);
  HWND top = CreateWindowExW(WS_EX_TOPMOST, L"probe", L"probe", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, W, H, nullptr, nullptr, c.hInstance, nullptr);
  HWND child = CreateWindowExW(0, L"probe", L"view", WS_CHILD | WS_VISIBLE, 0, 0, W, H, top, nullptr, c.hInstance, nullptr); Pump();
  ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; D3D_FEATURE_LEVEL level{};
  HRESULT made = D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
  if (FAILED(made)) { printf("no hardware device, WARP\n"); NEED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context)); }
  ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> adapter; ComPtr<IDXGIFactory2> factory; NEED(device.As(&dxgi)); NEED(dxgi->GetAdapter(&adapter)); NEED(adapter->GetParent(IID_PPV_ARGS(&factory))); DXGI_ADAPTER_DESC about{}; adapter->GetDesc(&about);
  printf("screen %dx%d, %ls, level %x\n", W, H, about.Description, level);
  std::vector<uint32_t> picture(size_t(W) * H); HANDLE dwm = Dwm(), self = GetCurrentProcess();
  const auto paint = [&](int n) { for (int y = 0; y < H; y += 4) memset(&picture[size_t(y) * W], 0, 8); picture[size_t(n % H) * W] = 0xffffffff; };
  for (auto& p : picture) p = 0xff14b43c;  // BGRA green
  // --- 1: as Flutter draws
  {
    ComPtr<IDXGISwapChain1> chain; DXGI_SWAP_CHAIN_DESC1 d{}; d.Width = W; d.Height = H; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 1; d.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
    NEED(factory->CreateSwapChainForHwnd(device.Get(), child, &d, nullptr, nullptr, &chain)); ComPtr<ID3D11Texture2D> back; NEED(chain->GetBuffer(0, IID_PPV_ARGS(&back))); ComPtr<ID3D11RenderTargetView> window; NEED(device->CreateRenderTargetView(back.Get(), nullptr, &window));
    const char* code = "Texture2D t:register(t0);SamplerState s:register(s0);struct V{float4 p:SV_Position;float2 u:TEXCOORD;};V v(uint i:SV_VertexID){V o;o.u=float2((i<<1)&2,i&2);o.p=float4(o.u*float2(2,-2)+float2(-1,1),0.5,1);return o;}float4 p(V i):SV_Target{return t.Sample(s,i.u);}";
    ComPtr<ID3DBlob> vb, pb, bad; NEED(D3DCompile(code, strlen(code), nullptr, nullptr, nullptr, "v", "vs_4_0", 0, 0, &vb, &bad)); NEED(D3DCompile(code, strlen(code), nullptr, nullptr, nullptr, "p", "ps_4_0", 0, 0, &pb, &bad));
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps; NEED(device->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &vs)); NEED(device->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ps));
    const auto texture = [&](UINT samples, DXGI_FORMAT format, UINT bind) { D3D11_TEXTURE2D_DESC t{UINT(W), UINT(H), 1, 1, format, {samples, 0}, D3D11_USAGE_DEFAULT, bind, 0, 0}; ComPtr<ID3D11Texture2D> out; NEED(device->CreateTexture2D(&t, nullptr, &out)); return out; };
    auto source = texture(1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE), many = texture(4, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_RENDER_TARGET), depth = texture(4, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL), one = texture(1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
    ComPtr<ID3D11ShaderResourceView> sourceView, oneView; ComPtr<ID3D11RenderTargetView> manyView; ComPtr<ID3D11DepthStencilView> depthView; NEED(device->CreateShaderResourceView(source.Get(), nullptr, &sourceView)); NEED(device->CreateShaderResourceView(one.Get(), nullptr, &oneView)); NEED(device->CreateRenderTargetView(many.Get(), nullptr, &manyView)); NEED(device->CreateDepthStencilView(depth.Get(), nullptr, &depthView));
    D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; ComPtr<ID3D11SamplerState> sampler; NEED(device->CreateSamplerState(&sd, &sampler)); D3D11_VIEWPORT port{0, 0, float(W), float(H), 0, 1};
    const double cpu = Cpu(self), other = Cpu(dwm), began = Now(); double busy = 0; int frames = 0;
    for (; Now() - began < seconds; ++frames) {
      paint(frames); const double at = Now(); context->UpdateSubresource(source.Get(), 0, nullptr, picture.data(), W * 4, 0);
      const float black[4] = {0, 0, 0, 1}; context->ClearRenderTargetView(manyView.Get(), black); context->ClearDepthStencilView(depthView.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
      context->OMSetRenderTargets(1, manyView.GetAddressOf(), depthView.Get()); context->RSSetViewports(1, &port); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); context->VSSetShader(vs.Get(), nullptr, 0); context->PSSetShader(ps.Get(), nullptr, 0); context->PSSetSamplers(0, 1, sampler.GetAddressOf());
      context->PSSetShaderResources(0, 1, sourceView.GetAddressOf()); context->Draw(3, 0); context->ResolveSubresource(one.Get(), 0, many.Get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
      context->OMSetRenderTargets(1, window.GetAddressOf(), nullptr); context->PSSetShaderResources(0, 1, oneView.GetAddressOf()); context->Draw(3, 0); NEED(chain->Present(0, 0)); ID3D11ShaderResourceView* none = nullptr; context->PSSetShaderResources(0, 1, &none); busy += Now() - at; Pump();
      while (Now() - began < double(frames + 1) / fps) Sleep(1);
    }
    const double wall = Now() - began; printf("as Flutter draws: %.1f a second, %.2f ms in the calls, this program %.0f %% of one processor, the desktop's %.0f %%, together %.2f ms a picture\n", frames / wall, busy / frames * 1000, (Cpu(self) - cpu) / wall * 100, (Cpu(dwm) - other) / wall * 100, ((Cpu(self) - cpu) + (Cpu(dwm) - other)) / frames * 1000);
    context->ClearState(); context->Flush();
  }
  DestroyWindow(child); child = CreateWindowExW(0, L"probe", L"view", WS_CHILD | WS_VISIBLE, 0, 0, W, H, top, nullptr, c.hInstance, nullptr); UpdateWindow(child); Pump(); Sleep(300);
  // --- 2: straight to Windows, over the child window, with a hole
  int wrong = 0;
  for (const bool shared : {true, false}) {
    ComPtr<IDXGISwapChain1> chain; DXGI_SWAP_CHAIN_DESC1 d{}; d.Width = W; d.Height = H; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.Scaling = DXGI_SCALING_STRETCH; d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    NEED(factory->CreateSwapChainForComposition(device.Get(), &d, nullptr, &chain)); ComPtr<IDCompositionDevice> composition; NEED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition))); ComPtr<IDCompositionTarget> target; NEED(composition->CreateTargetForHwnd(top, TRUE, &target));
    ComPtr<IDCompositionVisual> root; NEED(composition->CreateVisual(&root)); const D2D_RECT_F hole{W * 0.4f, 0, W * 0.6f, 60.f};
    if (shared) { const D2D_RECT_F parts[] = {{0, 0, hole.left, hole.bottom}, {hole.right, 0, float(W), hole.bottom}, {0, hole.bottom, float(W), float(H)}}; for (const auto& part : parts) { ComPtr<IDCompositionVisual> v; NEED(composition->CreateVisual(&v)); NEED(v->SetContent(chain.Get())); NEED(v->SetClip(part)); NEED(root->AddVisual(v.Get(), FALSE, nullptr)); } }
    else NEED(root->SetContent(chain.Get()));
    NEED(target->SetRoot(root.Get())); NEED(composition->Commit());
    const double cpu = Cpu(self), other = Cpu(dwm), began = Now(); double busy = 0; int frames = 0;
    for (; Now() - began < seconds; ++frames) {
      paint(frames); const double at = Now(); ComPtr<ID3D11Texture2D> back; NEED(chain->GetBuffer(0, IID_PPV_ARGS(&back))); context->UpdateSubresource(back.Get(), 0, nullptr, picture.data(), W * 4, 0); back.Reset(); NEED(chain->Present(0, 0)); busy += Now() - at; Pump();
      while (Now() - began < double(frames + 1) / fps) Sleep(1);
    }
    const double wall = Now() - began; printf("straight%s: %.1f a second, %.2f ms in the calls, this program %.0f %% of one processor, the desktop's %.0f %%, together %.2f ms a picture\n", shared ? " with a hole" : "", frames / wall, busy / frames * 1000, (Cpu(self) - cpu) / wall * 100, (Cpu(dwm) - other) / wall * 100, ((Cpu(self) - cpu) + (Cpu(dwm) - other)) / frames * 1000);
    Sleep(300); const COLORREF in = Pixel(W / 2, 30), left = Pixel(W / 5, 31), right = Pixel(W * 4 / 5, 31), below = Pixel(W / 2, H / 2 + 1); const HWND under = WindowFromPoint({W / 2, H / 2});
    printf("  hole %06lx, left %06lx, right %06lx, middle %06lx, the pointer meets %s\n", in, left, right, below, under == child ? "the view" : under == top ? "the window" : "another"); const COLORREF green = RGB(0x14, 0xb4, 0x3c), red = RGB(220, 20, 20);
    if (left != green || right != green || below != green || under != child || in != (shared ? red : green)) { ++wrong; printf("  WRONG\n"); }
    NEED(target->SetRoot(nullptr)); NEED(composition->Commit()); Sleep(200); const COLORREF after = Pixel(W / 2, H / 2 + 1); printf("  taken away: %06lx\n", after); if (after != red) { ++wrong; printf("  WRONG\n"); }
  }
  printf("wrong: %d\n", wrong); return wrong ? 1 : 0;
}
