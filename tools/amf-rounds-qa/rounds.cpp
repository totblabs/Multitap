// A new size of the picture, again and again, on the path of an AMD card: the capture and its encoder go, their Direct3D device stays, and the next
// capture and encoder are made on it side by side (agent.hpp, startStream's capture thread). A real PC with an AMD card lost the worker there once
// (Host 1.1.123, 0xC0000005, after the display was set and before a row of the new epoch).
//
// The capture, the devices, the early open, the encoder and gpu_h264_amf.cpp are the product's own. AMD's runtime is runtime.cpp in System32, and
// as-amd.mjs has made this build take Windows' software renderer for an AMD card. So it can find a fault of the Host in this order, not one of AMD's.
//   AmfRounds.exe <case> <seconds> <seed>
// cases: order, held, cancel, warm, other, mix; and two things that the Host would have to survive only if AMD's runtime did them: late, left
#include "media.hpp"
#include "media_warmup.hpp"
#include "encoder_early.hpp"
#include "gpu_h264.hpp"
#include "support.hpp"
#include "plan.hpp"
#include <psapi.h>
#include <d3d11_4.h>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>
#pragma comment(lib, "psapi.lib")
namespace {
using namespace host;
using Clock_ = std::chrono::steady_clock;
Plan plan;
std::mt19937 dice;
int among(int low, int high) { return std::uniform_int_distribution<int>(low, high)(dice); }
bool chance(double part) { return std::uniform_real_distribution<double>(0, 1)(dice) < part; }
struct Count { long rounds = 0, pictures = 0, textures = 0, amf = 0, cpu = 0, early = 0, earlyOther = 0, earlyFailed = 0, cold = 0, wgc = 0, gdi = 0, stopped = 0, errors = 0, modes = 0, modeFailed = 0, left = 0, moved = 0, fallbacks = 0; } count;
std::map<std::string, long> errors; std::set<HMODULE> bases;
void print(const char* text) { std::fputs(text, stdout); std::fputc('\n', stdout); std::fflush(stdout); }

// Something that changes on the screen, so that the compositor has pictures to give.
DWORD WINAPI show(void*) {
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP | WS_VISIBLE, 40, 40, 320, 200, nullptr, nullptr, nullptr, nullptr);
  for (uint32_t n = 0;; ++n) {
    MSG message; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    if (const HDC dc = GetDC(window)) { RECT all{0, 0, 320, 200}; const HBRUSH brush = CreateSolidBrush(RGB(n * 7 & 255, n * 3 & 255, n * 11 & 255)); FillRect(dc, &all, brush); DeleteObject(brush); ReleaseDC(window, dc); }
    Sleep(15);
  }
}
std::vector<DEVMODEW> modes() {
  std::vector<DEVMODEW> found; std::set<std::pair<DWORD, DWORD>> seen;
  for (DWORD n = 0;; ++n) { DEVMODEW mode{}; mode.dmSize = sizeof mode; if (!EnumDisplaySettingsW(nullptr, n, &mode)) break; if (mode.dmBitsPerPel == 32 && mode.dmPelsWidth >= 800 && mode.dmPelsWidth <= 1600 && mode.dmPelsHeight <= 1200 && !(mode.dmPelsHeight & 1) && !(mode.dmPelsWidth & 1) && seen.insert({mode.dmPelsWidth, mode.dmPelsHeight}).second) found.push_back(mode); }
  return found;
}
struct Stopped {};
struct Way {
  int pictures = 0;
  int cancelMs = -1;        // the epoch is stopped this long after the early open began, before its capture is there
  bool cancelBuilt = false; // or right after its capture is there
  bool otherDevice = false; // the capture does not take the device that the early encoder is on
  bool again = false;       // the capture is made again beside the running encoder
};
long long privateBytes() { PROCESS_MEMORY_COUNTERS_EX memory{}; GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof memory); return (long long)memory.PrivateUsage >> 20; }

// agent.hpp, in its order: the two slots, the device's keeper, the early open, then the capture on the same device.
void epoch(CaptureDevices& devices, RECT source, const Way& way) {
  const int width = source.right - source.left, height = source.bottom - source.top; static constexpr int fps = 60, bitrate = 8'000'000;
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  try {
    std::optional<Capture> captureSlot; std::optional<Encoder> encoderSlot;
    struct Keep { CaptureDevices& devices; std::optional<Capture>& capture; ~Keep() { try { if (capture) devices.keep(capture->sharedDevice()); } catch (...) { } } } keep{devices, captureSlot};
    EarlyEncoderOpen early;
    std::shared_ptr<ID3D11Device> startDevice;
    {
      auto warmDevice = devices.take(); startDevice = warmDevice; if (!warmDevice) ++count.cold;
      if (warmDevice) {
        shareCaptureDevice(warmDevice.get()); const auto adapter = captureDeviceGpuAdapter(warmDevice.get());
        early.begin(adapter, warmDevice.get(), [&devices, &encoderSlot, width, height, adapter, device = warmDevice] {
          struct Apartment { HRESULT entered = CoInitializeEx(nullptr, COINIT_MULTITHREADED); ~Apartment() { if (SUCCEEDED(entered)) CoUninitialize(); } } apartment;
          devices.awaitEncoder(); encoderSlot.emplace(width, height, fps, bitrate, EncoderTuning{}, EncoderBackend::automatic, adapter, device.get()); });
      }
      if (way.cancelMs >= 0) { Sleep(DWORD(way.cancelMs)); throw Stopped{}; }
      if (way.otherDevice) { warmDevice.reset(); startDevice.reset(); }
      captureSlot.emplace(width, height, source, std::move(warmDevice));
    }
    Capture& capture = *captureSlot; const auto onGdi = [&] { return std::string_view(capture.backend()) == "gdi"; };
    if (way.cancelBuilt) throw Stopped{};
    retryWgcOnDevice(devices, std::move(startDevice), onGdi, [] { return false; }, [](std::chrono::milliseconds wait) { std::this_thread::sleep_for(wait); },
      [&](const std::shared_ptr<ID3D11Device>& given) { try { captureSlot.reset(); captureSlot.emplace(width, height, source, given); } catch (...) { captureSlot.reset(); captureSlot.emplace(width, height, source, std::shared_ptr<ID3D11Device>{}); } }, [] {});
    ++(onGdi() ? count.gdi : count.wgc);
    const auto settled = early.settled(capture.adapterLuid(), capture.gpuDevice());
    ++(settled == earlyOpenUsed ? count.early : settled == earlyOpenOtherDevice ? count.earlyOther : count.earlyFailed);
    if (settled != earlyOpenUsed) { encoderSlot.reset(); devices.awaitEncoder(); encoderSlot.emplace(width, height, fps, bitrate, EncoderTuning{}, EncoderBackend::automatic, capture.adapterLuid(), capture.gpuDevice()); }
    Encoder& encoder = *encoderSlot; const auto arm = [&] { (void)capture.armGpuOutput(encoder.textureDevice(), hardwareEncoderBackend(encoder.backend()), hardwareEncoderBackend(encoder.backend())); };
    arm(); (void)capture.raiseGpuThreadPriority(); const bool began = encoder.backend() == EncoderBackend::amf; ++(began ? count.amf : count.cpu);
    const auto beginning = Clock_::now(); uint64_t last = 0;
    for (int n = 0; n < way.pictures; ++n) {
      if (way.again && n == way.pictures / 2) { auto device = capture.sharedDevice(); captureSlot.reset(); captureSlot.emplace(width, height, source, std::move(device)); arm(); }
      capture.gpuOutput(chance(0.85)); (void)capture.frame(); const auto picture = capture.encoderPicture(); if (picture.texture) ++count.textures;
      const auto pts = std::max<uint64_t>(last + 1, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock_::now() - beginning).count())); last = pts;
      if (chance(0.1)) (void)encoder.setBitrate(among(2, 20) * 1'000'000); if (chance(0.05)) encoder.requestKeyFrame(); if (chance(0.05)) (void)encoder.setFrameRate(among(20, 60));
      encoder.encode(picture, pts, [](Frame frame) { if (frame.bytes.empty()) throw std::runtime_error("an empty picture"); ++count.pictures; });
      if (chance(0.3)) std::this_thread::sleep_for(std::chrono::milliseconds(among(1, 12)));
    }
    if (began && encoder.backend() != EncoderBackend::amf) ++count.fallbacks;
  } catch (const Stopped&) { ++count.stopped; }
  catch (const std::exception& error) { ++count.errors; if (++errors[error.what()] == 1) print((std::string("  an epoch ended with: ") + error.what()).c_str()); }
  if (SUCCEEDED(com)) CoUninitialize();
}
LONG WINAPI last(EXCEPTION_POINTERS* fault) {
  char text[400]; const auto* record = fault->ExceptionRecord; HMODULE module = nullptr; wchar_t name[MAX_PATH] = L"no module";
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(record->ExceptionAddress), &module) && module) GetModuleFileNameW(module, name, MAX_PATH);
  std::string old; for (const auto base : bases) { const auto at = uintptr_t(record->ExceptionAddress) - uintptr_t(base); if (at < 0x1000000) old = " (where amfrt64.dll has been, +" + std::to_string(at) + ")"; }
  std::snprintf(text, sizeof text, "DIED: 0x%08lX at %p in %ls%s, round %ld, %s of %p", record->ExceptionCode, record->ExceptionAddress, name, old.c_str(), count.rounds, record->NumberParameters > 1 ? record->ExceptionInformation[0] == 8 ? "running" : record->ExceptionInformation[0] ? "writing" : "reading" : "-", record->NumberParameters > 1 ? reinterpret_cast<void*>(record->ExceptionInformation[1]) : nullptr);
  print(text); return EXCEPTION_CONTINUE_SEARCH;
}
}
int wmain(int arguments, wchar_t** argument) {
  if (arguments != 4) { print("AmfRounds.exe <case> <seconds> <seed>"); return 2; }
  std::string name; for (const wchar_t* c = argument[1]; *c; ++c) name += char(*c); const int seconds = _wtoi(argument[2]); dice.seed(unsigned(_wtoi(argument[3])));
  SetUnhandledExceptionFilter(last); SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  SetEnvironmentVariableW(L"AMF_ROUNDS_PLAN", std::to_wstring(uintptr_t(&plan)).c_str());
  if (name == "boom") RtlFillMemory(reinterpret_cast<void*>(0x7ffe0000), 64, 1);  // Windows writes a death down here: seen before anything is tried
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); CloseHandle(CreateThread(nullptr, 0, show, nullptr, 0, nullptr));
  const auto adapters = gpu::enumerateAdapters(); for (const auto& adapter : adapters) print(("adapter " + gpu::adapterLuidText(adapter.luid) + " " + adapter.description).c_str());
  const auto first = defaultCaptureAdapter(); print(("a capture's device would be on " + (first ? gpu::adapterLuidText(*first) : std::string("none"))).c_str());
  const auto sizes = modes(); print((name + ": " + std::to_string(sizes.size()) + " sizes of the display, heap " + (GetModuleHandleW(L"verifier.dll") ? "checked" : "as usual")).c_str());
  DWORD handles = 0; auto devices = std::make_unique<CaptureDevices>(windowsCaptureDeviceAccess()); const auto until = Clock_::now() + std::chrono::seconds(seconds); auto told = Clock_::now();
  void* taken = nullptr; HMODULE before = nullptr;
  while (Clock_::now() < until) {
    ++count.rounds; const std::string kind = name != "mix" ? name : std::vector<std::string>{"order", "order", "held", "cancel", "warm", "other"}[size_t(among(0, 5))];
    plan.initMs = 60; plan.readMs = 5; plan.fails = failsNot; plan.failsFrom = 0; plan.lateMs = kind == "late" ? 40 : 0; plan.leaves = kind == "left";
    Way way; way.pictures = among(0, 12);
    if (kind == "held") { const int how = among(0, 9); plan.fails = how < 5 ? failsQuery : how < 7 ? failsLost : how < 9 ? failsSubmit : failsNever; plan.failsFrom = among(0, 6); plan.readMs = among(0, 40); way.pictures = among(1, 10); }
    if (kind == "cancel") { if (chance(0.7)) way.cancelMs = among(0, 110); else way.cancelBuilt = true; if (chance(0.1)) plan.fails = failsInit; }
    if (kind == "other") { way.otherDevice = chance(0.5); way.again = !way.otherDevice; way.pictures = among(2, 12); }
    if (kind == "warm") { devices = std::make_unique<CaptureDevices>(windowsCaptureDeviceAccess()); devices->warm(true); if (chance(0.5)) Sleep(DWORD(among(0, 250))); }
    // A capture that made its own device has it on another software renderer here than warm() does, which no take() hands on (one card in the product): made anew.
    else if (!devices->holding() || devices->lastTake() == captureTakeOtherAdapter) { devices->clear(); devices->warm(false); devices->join(); }
    // The display first, and the epoch at once after it, while Windows still puts it in place.
    if (sizes.size() > 1 && chance(0.8)) { auto mode = sizes[size_t(among(0, int(sizes.size()) - 1))]; mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT; if (ChangeDisplaySettingsW(&mode, CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL) ++count.modes; else ++count.modeFailed; }
    const RECT source{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    std::thread([&] { epoch(*devices, source, way); }).join();
    if (kind == "warm" && chance(0.5)) { plan.readMs = 3; Way next; next.pictures = among(0, 6); std::thread([&] { epoch(*devices, source, next); }).join(); }
    if (kind == "warm") devices->join();
    for (const auto& adapter : adapters) gpu::forgetAdapterFailures(adapter.luid);
    // left: what was at the library's place is used by something else before the next encoder, as another library would.
    if (const auto now = GetModuleHandleW(L"amfrt64.dll")) { ++count.left; bases.insert(now); before = now; }
    else if (kind == "left" && before) { if (taken) VirtualFree(taken, 0, MEM_RELEASE); taken = VirtualAlloc(before, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); if (taken) ++count.moved; }
    if (Clock_::now() - told > std::chrono::seconds(30)) { told = Clock_::now(); GetProcessHandleCount(GetCurrentProcess(), &handles); char text[300]; std::snprintf(text, sizeof text, "  %ld rounds, %ld pictures, %lld MB, %lu handles, runtime loaded %ld times and gone %ld", count.rounds, count.pictures, privateBytes(), handles, plan.loads.load(), plan.unloads.load()); print(text); }
  }
  devices.reset(); Sleep(200); ChangeDisplaySettingsW(nullptr, 0);
  char text[1400]; std::snprintf(text, sizeof text, "RESULT %s: %ld epochs (display changed before %ld, refused %ld), WGC %ld, GDI %ld, encoder on the made-up card %ld, on the CPU %ld, opened early %ld, early on another device %ld, early none or failed %ld, no device kept %ld, stopped %ld, ended with an error %ld, "
    "failed in the stream %ld; pictures %ld, of them from a texture %ld; runtime: loaded %ld, gone %ld, still there after %ld epochs, encoders %ld, closed %ld, pictures given %ld, read by its thread %ld, ended with a picture held %ld, a texture gone too early %ld, own object found again %ld, late calls %ld, place taken %ld",
    name.c_str(), count.rounds, count.modes, count.modeFailed, count.wgc, count.gdi, count.amf, count.cpu, count.early, count.earlyOther, count.earlyFailed, count.cold, count.stopped, count.errors, count.fallbacks, count.pictures, count.textures,
    plan.loads.load(), plan.unloads.load(), count.left, plan.opened.load(), plan.closed.load(), plan.submitted.load(), plan.read.load(), plan.heldAtEnd.load(), plan.lost.load(), plan.found.load(), plan.lateCalls.load(), count.moved);
  print(text); for (const auto& [what, times] : errors) print(("  " + std::to_string(times) + " times: " + what).c_str());
  if (SUCCEEDED(com)) CoUninitialize();
  const bool never = name == "cancel" ? !count.stopped || !plan.opened : !count.amf || (name == "other" ? !count.earlyOther : count.early * 10 < count.amf * (name == "mix" ? 5 : 8));
  if (never) print("NOT TRIED: the encoder on the made-up card, or the early open, did not come often enough"); const bool wrong = plan.lost || plan.opened != plan.closed || never; std::fflush(stdout); TerminateProcess(GetCurrentProcess(), wrong ? 3 : 0); return 0;
}
