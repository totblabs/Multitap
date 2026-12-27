// Faster stream start (media_warmup.hpp): which device the next capture of a
// worker starts with, the warm-up beside the display preparation, the cached
// WGC support answer, real hardware D3D11 devices on this PC (created and
// compared only: no capture, display, audio stream or input) and the worker's
// call sites.
#include "media_warmup.hpp"
#include "capture_service_hold.hpp"
#include "encoder_early.hpp"
#include "render_adapter_choice.hpp"
#include <d3d11.h>
#include <winsvc.h>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
using namespace host;
namespace {
int checks = 0;
void require(bool value, const char* reason) { ++checks; if (!value) throw std::runtime_error(reason); }
// Stand-ins: never dereferenced, every device operation goes through the access.
struct FakeDevices {
  std::vector<int> objects = std::vector<int>(8);
  std::shared_ptr<ID3D11Device> device(size_t index) { return std::shared_ptr<ID3D11Device>(reinterpret_cast<ID3D11Device*>(&objects[index]), [](ID3D11Device*) {}); }
  size_t index(ID3D11Device* device) { return size_t(reinterpret_cast<int*>(device) - objects.data()); }
};
struct World {
  FakeDevices fakes; std::atomic<int> created{0}, warmedCapture{0}, warmedAudio{0}, warmedEncoder{0};
  std::atomic<uint64_t> current{7}; std::vector<uint64_t> adapters = std::vector<uint64_t>(8, 7); std::vector<bool> removed = std::vector<bool>(8, false);
  std::atomic<bool> block{false}, throwOnCreate{false}; std::atomic<ID3D11Device*> capturedWith{nullptr}, encodedWith{nullptr}; std::atomic<bool> holdEncoder{false}, throwInEncoder{false};
  CaptureDeviceAccess access() {
    CaptureDeviceAccess value;
    value.create = [this] { if (throwOnCreate) throw std::runtime_error("no device"); while (block) std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++created; return fakes.device(5); };
    value.adapter = [this](ID3D11Device* device) -> std::optional<uint64_t> { const auto at = fakes.index(device); if (adapters[at] == 0) return std::nullopt; return adapters[at]; };
    value.current = [this]() -> std::optional<uint64_t> { if (!current) return std::nullopt; return current.load(); };
    value.removed = [this](ID3D11Device* device) { return bool(removed[fakes.index(device)]); };
    value.warmCapture = [this](ID3D11Device* device) { capturedWith = device; ++warmedCapture; };
    value.warmAudio = [this] { ++warmedAudio; };
    value.warmEncoder = [this](ID3D11Device* device) { encodedWith = device; ++warmedEncoder; if (throwInEncoder) throw std::runtime_error("no encoder"); while (holdEncoder) std::this_thread::sleep_for(std::chrono::milliseconds(1)); };
    return value;
  }
};

// A start's or a resize's WGC tries (capture_wgc_retry.hpp) build again on the device the first build was
// given. Field 12-17: each try made a new device, so the encoder opened beside the first build was dropped
// and opened again (311 ms on top of 2091 ms of tries).
void wgcTriesKeepTheDevice() {
  const auto noSleep = [](std::chrono::milliseconds) {};
  const auto running = [] { return false; };
  {  // Every try is built on the start's device, and the encoder opened on it stands.
    World w; CaptureDevices devices(w.access());
    devices.keep(w.fakes.device(1));
    auto device = devices.take();
    EarlyEncoderOpen early; std::atomic<int> opens{0};
    early.begin(uint64_t(7), device.get(), [&] { ++opens; });
    std::vector<ID3D11Device*> built{device.get()};
    bool gdi = true; int notes = 0;
    retryWgcOnDevice(devices, device, [&] { return gdi; }, running, noSleep,
      [&](const std::shared_ptr<ID3D11Device>& given) { built.push_back(given.get()); if (built.size() == 3) gdi = false; }, [&] { ++notes; });
    require(built.size() == 3 && built[1] == device.get() && built[2] == device.get(), "A WGC try was not built on the start's device");
    require(early.settled(uint64_t(7), built.back()) == earlyOpenUsed && opens == 1, "The encoder opened beside the first build does not stand after the tries");
    require(w.created == 0 && !devices.holding() && notes == 3, "A try made a device, the keeper still holds one, or a build was not noted");
  }
  {  // At most the start's waits, in order, while the capture stays on GDI.
    World w; CaptureDevices devices(w.access());
    std::vector<std::chrono::milliseconds> waits; int builds = 0;
    retryWgcOnDevice(devices, w.fakes.device(1), [] { return true; }, running,
      [&](std::chrono::milliseconds wait) { waits.push_back(wait); }, [&](const std::shared_ptr<ID3D11Device>& given) { builds += given.get() == w.fakes.device(1).get(); }, [] {});
    require(waits == std::vector<std::chrono::milliseconds>(wgcStartRetries.begin(), wgcStartRetries.end()) && builds == int(wgcStartRetries.size()), "The tries are not the start's waits on the same device");
  }
  {  // A device removed meanwhile, or now on another adapter, is not built on again: the capture makes its own.
    World w; CaptureDevices devices(w.access());
    std::vector<ID3D11Device*> built;
    w.removed[2] = true;
    retryWgcOnDevice(devices, w.fakes.device(2), [&] { return built.empty(); }, running, noSleep,
      [&](const std::shared_ptr<ID3D11Device>& given) { built.push_back(given.get()); }, [] {});
    require(built.size() == 1 && built[0] == nullptr && devices.lastTake() == captureTakeRemoved, "A removed device was built on again");
    w.current = 9; built.clear();
    retryWgcOnDevice(devices, w.fakes.device(1), [&] { return built.empty(); }, running, noSleep,
      [&](const std::shared_ptr<ID3D11Device>& given) { built.push_back(given.get()); }, [] {});
    require(built.size() == 1 && built[0] == nullptr && devices.lastTake() == captureTakeOtherAdapter, "A device on another adapter was built on again");
  }
  {  // Nothing is tried on WGC, or once the stream stops.
    World w; CaptureDevices devices(w.access()); int builds = 0;
    retryWgcOnDevice(devices, w.fakes.device(1), [] { return false; }, running, noSleep, [&](const std::shared_ptr<ID3D11Device>&) { ++builds; }, [] {});
    retryWgcOnDevice(devices, w.fakes.device(1), [] { return true; }, [] { return true; }, noSleep, [&](const std::shared_ptr<ID3D11Device>&) { ++builds; }, [] {});
    require(builds == 0 && !devices.holding(), "A capture on WGC or a stopped stream was built again");
  }
}

void handOver() {
  {  // A kept device is the next capture's, once.
    World w; CaptureDevices devices(w.access());
    require(!devices.take() && devices.lastTake() == captureTakeNone, "Nothing kept, yet a device was handed out");
    devices.keep(w.fakes.device(1));
    require(devices.take().get() == w.fakes.device(1).get() && devices.lastTake() == captureTakeHanded, "A resize restart did not get the previous capture's device");
    require(!devices.take() && !devices.holding() && devices.lastTake() == captureTakeNone, "A kept device was handed out twice");
  }
  {  // Only on the adapter a new device would be created on now.
    World w; CaptureDevices devices(w.access());
    devices.keep(w.fakes.device(1)); w.current = 9;
    require(!devices.take() && !devices.holding() && devices.lastTake() == captureTakeOtherAdapter, "A device on another adapter than the current default was handed out");
    w.current = 0; devices.keep(w.fakes.device(1));
    require(!devices.take() && devices.lastTake() == captureTakeOtherAdapter, "A device was handed out while the default adapter was unreadable");
    w.current = 7; w.adapters[2] = 0; devices.keep(w.fakes.device(2));
    require(!devices.take() && devices.lastTake() == captureTakeOtherAdapter, "A device whose adapter was unreadable was handed out");
  }
  {  // Never a removed device; strict without a removal check.
    World w; CaptureDevices devices(w.access());
    w.removed[3] = true; devices.keep(w.fakes.device(3));
    require(!devices.take() && devices.lastTake() == captureTakeRemoved, "A removed device was handed out");
    auto strict = w.access(); strict.removed = nullptr; CaptureDevices unchecked(strict);
    unchecked.keep(w.fakes.device(1));
    require(!unchecked.take() && unchecked.lastTake() == captureTakeRemoved, "A device was handed out without a removal check");
  }
  {  // clear() and an empty keep() drop the device.
    World w; CaptureDevices devices(w.access());
    devices.keep(w.fakes.device(1)); devices.clear();
    require(!devices.holding() && !devices.take(), "clear() kept the device");
    devices.keep(w.fakes.device(1)); devices.keep({});
    require(!devices.take(), "An empty keep() (a WARP or GDI capture) left the older device");
  }
}

void warmUp() {
  {  // The warm-up creates the device and loads WGC on its own thread; audio only when asked.
    World w; CaptureDevices devices(w.access());
    devices.warm(true); devices.join();
    require(w.created == 1 && w.warmedCapture == 1 && w.capturedWith.load() == w.fakes.device(5).get() && w.warmedAudio == 1, "The warm-up did not create the device, load WGC with it and open audio");
    require(devices.take().get() == w.fakes.device(5).get() && devices.lastTake() == captureTakeHanded, "The first capture did not get the warmed device");
    World quiet; CaptureDevices silent(quiet.access());
    silent.warm(false); silent.join();
    require(quiet.created == 1 && quiet.warmedAudio == 0, "A stream without audio opened the loopback endpoint");
  }
  {  // The encoder's warm-up has the stored device, holds neither the device nor the audio back, and may fail.
    World w; w.holdEncoder = true; CaptureDevices devices(w.access());
    devices.warm(true);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!w.warmedEncoder || !w.warmedAudio) && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(w.warmedEncoder == 1 && w.warmedAudio == 1 && w.encodedWith.load() == w.fakes.device(5).get(), "The encoder was not warmed on the warm device, or the audio waited for it");
    require(devices.take().get() == w.fakes.device(5).get() && devices.lastTake() == captureTakeHanded, "The first capture waited for the encoder's warm-up");
    // The stream's own encoder does wait: a card may have room for one only.
    std::atomic<bool> opened{false}; std::thread open([&] { (void)devices.awaitEncoder(); opened = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    require(!opened, "The stream's encoder opened beside the one being warmed");
    w.holdEncoder = false; open.join(); require(devices.awaitEncoder(), "The warm-up's encoder stayed marked as open"); devices.join();
    World hung; hung.holdEncoder = true; CaptureDevices bounded(hung.access(), std::chrono::milliseconds(20));
    bounded.warm(false); while (!hung.warmedEncoder) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(!bounded.awaitEncoder(), "A warm-up that does not end held the stream's encoder past the bound");
    hung.holdEncoder = false; bounded.join();
    World broken; broken.throwInEncoder = true; CaptureDevices failing(broken.access());
    failing.warm(true); failing.join();
    require(failing.awaitEncoder(), "An encoder that cannot open stayed marked as open");
    require(broken.warmedEncoder == 1 && broken.warmedAudio == 1 && failing.take().get() == broken.fakes.device(5).get(), "An encoder that cannot open took the device or the audio with it");
  }
  {  // A capture that arrives while the device is still being created waits for it.
    World w; w.block = true; CaptureDevices devices(w.access());
    devices.warm(false);
    // (On a busy machine the new thread itself may take longer than the pause to begin.)
    std::atomic<bool> begun{false}; std::shared_ptr<ID3D11Device> taken; std::thread capture([&] { begun = true; taken = devices.take(); });
    while (!begun) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    w.block = false; capture.join(); devices.join();
    require(taken.get() == w.fakes.device(5).get() && devices.lastTake() == captureTakeHanded, "A capture during the warm-up did not wait for its device");
    require(w.warmedEncoder == 0 && devices.awaitEncoder(), "An encoder was warmed for a capture that was already waiting");
  }
  {  // ... but only within the bound; the late device is then dropped, not stored.
    World w; w.block = true; CaptureDevices devices(w.access(), std::chrono::milliseconds(20));
    devices.warm(false);
    require(!devices.take() && devices.lastTake() == captureTakeLate, "A capture waited past the bound or got an unfinished device");
    w.block = false; devices.join();
    require(!devices.holding() && w.warmedEncoder == 0, "A warm-up that finished after the capture gave up stored its device, or opened an encoder beside the stream's cold start");
  }
  {  // A device kept while the warm-up still creates wins.
    World w; w.block = true; CaptureDevices devices(w.access());
    devices.warm(false); devices.keep(w.fakes.device(2)); w.block = false; devices.join();
    require(devices.take().get() == w.fakes.device(2).get(), "A warm-up replaced a device kept meanwhile");
  }
  {  // Nothing to warm while a device is held; a failed creation is only a cold start.
    World w; CaptureDevices devices(w.access());
    devices.keep(w.fakes.device(1)); devices.warm(true); devices.join();
    require(w.created == 0 && w.warmedAudio == 0, "A warm-up ran although a device was held");
    World broken; broken.throwOnCreate = true; CaptureDevices failing(broken.access());
    failing.warm(true); failing.join();
    require(!failing.take() && failing.lastTake() == captureTakeNone && broken.warmedCapture == 0 && broken.warmedEncoder == 0 && broken.warmedAudio == 1, "A failed device creation was not a plain cold start");
  }
}

// Windows' "capture supported" answer: asked until it is yes, then never again.
void supportCache() {
  CaptureSupportCache cache; int asked = 0; bool answer = false;
  const auto ask = [&] { ++asked; return answer; };
  require(!cache.supported(ask) && !cache.supported(ask) && asked == 2, "A no was kept instead of being asked again");
  answer = true;
  require(cache.supported(ask) && asked == 3, "A yes was not taken");
  answer = false;
  require(cache.supported(ask) && cache.supported(ask) && asked == 3, "Windows was asked again after a yes (18 ms per capture creation)");
}
std::string luidText(const std::optional<uint64_t>& luid) {
  if (!luid) return "none";
  char text[24]{}; std::snprintf(text, sizeof(text), "%08x:%08x", unsigned(*luid >> 32), unsigned(*luid & 0xffffffffu)); return text;
}
// This PC's own hardware devices (created and compared; nothing captured).
void realDevice() {
  Runtime runtime;  // the worker's process-wide apartment
  auto device = createCaptureDevice();
  if (!device) { std::cout << "{\"realDevice\":\"skipped: no hardware D3D11 device\"}\n"; return; }
  const auto adapter = captureDeviceAdapter(device.get()), current = defaultCaptureAdapter();
  require(adapter && current && *adapter == *current && !captureDeviceRemoved(device.get()), "A new capture device is not on the first DXGI adapter");
  CaptureDevices devices(windowsCaptureDeviceAccess());
  devices.keep(device);
  require(devices.take().get() == device.get(), "A real kept device was not handed on");
  // The warm device sits on the GPU the virtual display is asked to render on (render_adapter_choice.hpp). That is
  // Windows' first adapter once that display is the desktop; on another display (a virtual machine's console on the
  // Basic Render Driver) the first adapter is another one, and take() must then refuse it and say why.
  const auto warm = createWarmCaptureDevice();
  require(warm && warm.get() != device.get() && !captureDeviceRemoved(warm.get()), "No warm capture device was created");
  const auto warmAdapter = captureDeviceAdapter(warm.get());
  D3D_FEATURE_LEVEL level = warm->GetFeatureLevel();
  require(warmAdapter && level >= D3D_FEATURE_LEVEL_9_1 && (warm->GetCreationFlags() & D3D11_CREATE_DEVICE_BGRA_SUPPORT), "The warm device is not the capture's BGRA device");
  // The rule's answer from the inventory alone (a probe that opens nothing): the first GPU of a known vendor.
  const auto inventory = gpu::enumerateAdapters();
  const auto ruled = chooseNativeRenderAdapter(inventory, [](const gpu::Adapter& wanted) -> std::optional<uint64_t> { return wanted.luid; });
  require(ruled ? *warmAdapter == *ruled : *warmAdapter == *current, "The warm device is not on the GPU the virtual display is asked to render on (or, without one, on the first adapter)");
  devices.warm(false);
  const auto warmed = devices.take(); devices.join();
  if (*warmAdapter == *current) require(warmed && warmed.get() != device.get() && captureDeviceAdapter(warmed.get()) == current && devices.lastTake() == captureTakeHanded, "The real warm-up's device on the first adapter was not handed on");
  else require(!warmed && devices.lastTake() == captureTakeOtherAdapter, "A warm device on another adapter than the first was handed on, or the reason was not recorded");
  std::cout << "{\"realDevice\":{\"firstAdapter\":\"" << luidText(current) << "\",\"warmAdapter\":\"" << luidText(warmAdapter) << "\",\"ruled\":\"" << luidText(ruled) << "\",\"take\":" << devices.lastTake() << "}}\n";
}

// capture-hold-v1 (capture_service_hold.hpp): one answer kept until the worker ends, and nothing ever waits for it.
void holdsTheCaptureService() {
  const auto until = [](auto&& done) { const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5); while (!done() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1)); return done(); };
  struct Asked { std::atomic<int> asks{0}, live{0}; std::atomic<bool> block{false}; };
  const auto asked = std::make_shared<Asked>();
  const auto ask = [asked]() -> CaptureServiceHold::Token { ++asked->asks; while (asked->block) std::this_thread::sleep_for(std::chrono::milliseconds(1)); ++asked->live; return CaptureServiceHold::Token(asked.get(), [asked](void*) { --asked->live; }); };
  {
    CaptureServiceHold hold; require(hold.standing() == 0, "Nothing was asked for yet");
    hold.begin(ask); require(until([&] { return hold.holding(); }) && asked->live == 1 && hold.standing() == 2, "An answer was not kept");
    hold.begin(ask); std::this_thread::sleep_for(std::chrono::milliseconds(20));
    require(asked->asks == 1, "A second warm-up asked again while an answer was held");
  }
  require(asked->live == 0, "The worker's end did not let the capture service go");
  {
    CaptureServiceHold hold;
    hold.begin([]() -> CaptureServiceHold::Token { throw std::runtime_error("no capture"); });
    hold.begin([]() -> CaptureServiceHold::Token { return {}; });
    require(until([&] { hold.begin(ask); return hold.holding(); }), "A warm-up after a refused one did not ask again");
  }
  require(until([&] { return asked->live == 0; }), "An answer was left behind");
  {
    asked->block = true; const int before = asked->asks;
    auto hold = std::make_unique<CaptureServiceHold>(); hold->begin(ask); require(until([&] { return asked->asks == before + 1; }) && hold->standing() == 1, "Nothing was asked");
    const auto start = std::chrono::steady_clock::now(); hold.reset();
    require(std::chrono::steady_clock::now() - start < std::chrono::seconds(1), "The worker's end waited for Windows' answer");
    asked->block = false; require(until([&] { return asked->live == 0; }), "A late answer was kept after the worker ended");
  }
  // This PC's own service: up while the answer is held, whoever else uses it.
  const auto running = []() -> std::optional<bool> {
    struct Handle { SC_HANDLE value; ~Handle() { if (value) CloseServiceHandle(value); } } manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE)};
    std::vector<BYTE> bytes(250000); DWORD needed = 0, number = 0, resume = 0;
    if (!manager.value) return std::nullopt;
    (void)EnumServicesStatusExW(manager.value, SC_ENUM_PROCESS_INFO, SERVICE_TYPE_ALL, SERVICE_STATE_ALL, bytes.data(), DWORD(bytes.size()), &needed, &number, &resume, nullptr);
    const auto* rows = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(bytes.data()); std::optional<bool> any;
    for (DWORD at = 0; at < number; ++at) if (std::wstring_view(rows[at].lpServiceName).starts_with(L"CaptureService_")) any = any.value_or(false) || rows[at].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING;
    return any;
  };
  CaptureServiceHold hold; const auto start = std::chrono::steady_clock::now(); hold.begin(openCaptureService);
  const bool held = until([&] { return hold.holding(); }); const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  const auto up = running();
  if (held && up) require(*up, "Windows' capture service is not up while its item is held");
  std::cout << "{\"captureService\":{\"held\":" << (held ? "true" : "false") << ",\"ms\":" << took << ",\"up\":" << (up ? *up ? "true" : "false" : "null") << "}}\n";
}
std::string code(const char* path) {
  std::ifstream file(path); std::string line, text;
  while (std::getline(file, line)) { const auto at = line.find("//"); text += (at == std::string::npos ? line : line.substr(0, at)) + '\n'; }
  return text;
}
size_t count(const std::string& text, const std::string& needle) { size_t n = 0; for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n; return n; }
// The worker's call sites (a capture cannot be created on this PC).
void callSites() {
  const auto agent = code(MULTITAP_AGENT_SOURCE), service = code(MULTITAP_SERVICE_SOURCE), media = code(MULTITAP_MEDIA_SOURCE);
  require(agent.find("class Agent") != std::string::npos && service.find("interactiveWorker") != std::string::npos && media.find("struct Capture::Modern") != std::string::npos, "the sources were read");
  require(count(media, "IsSupported()") == 1 && count(media, "static void requireSupported(){if(!graphicsCaptureSupported())") == 1, "A capture asks Windows whether capture is supported again instead of the process's answer");
  // createCaptureHardwareDevice asks for a video-support device first and falls back to a plain one: both are hardware devices.
  require(count(media, "hr=createCaptureHardwareDevice(device,context);") == 1 && count(media, "D3D_DRIVER_TYPE_HARDWARE") == 2, "A capture creates its device differently from the warmed one");
  // Taken into a local first, so that its wait is timed apart from the capture's build (media_start_stages.hpp).
  // The warm device is created on one explicit adapter, by the display service's rule; a capture's own stays as it was.
  require(count(media, "chooseNativeRenderAdapter(gpu::enumerateAdapters(),") == 1 && count(media, "D3D_DRIVER_TYPE_UNKNOWN") == 2 && count(agent, "mediaStages.warm=captureDevices_.lastTake();") == 1, "The warm device is not created by the display's render adapter rule, or the start record does not carry take()'s answer");
  require(count(agent, "auto warmDevice=captureDevices_.take();") == 1 && count(agent, "captureSlot.emplace(width, height, startRect, std::move(warmDevice));") == 1, "A stream's first capture does not start with the kept or warmed device");
  require(count(agent, "keepCaptureDevice{captureDevices_,captureSlot}") == 1 && count(agent, "devices.keep(capture->sharedDevice())") == 1, "A capture no longer leaves its device for the next one");
  require(count(agent, "startDevice=warmDevice;") == 1 && count(agent, "retryWgcStart(startRect,std::move(startDevice));") == 1 && count(agent, "retryWgcOnDevice(captureDevices_,std::move(first),") == 1,
    "A start's WGC tries are not built on the device its first build was given");
  require(count(agent, "captureDevices_.keep(captureSlot->sharedDevice());captureSlot.reset();") == 1 && count(agent, "{auto kept=captureDevices_.take();captureSlot.emplace(width,height,current,kept);retryWgcStart(current,std::move(kept));}") == 1, "An encode-scale rebuild no longer keeps its device");
  // A driver reset (media.hpp withCaptureDevice): a running stream's capture that is made again leaves through dropCapture, which sees that its
  // device is gone, and the encoder is opened anew before the GPU path is armed. What a tick reads after its frame is followed like the frame.
  require(count(media, "withCaptureDevice(modern_") == 3 && count(media, "return readFrame(began);") == 1, "A read of the capture does not say that its device is gone");
  require(count(agent, "dropCapture();captureSlot.emplace(") == 2 && count(agent, "renewEncoder();armGpu();") == 2, "A capture made again after a driver reset leaves the encoder on the old device");
  const auto follows = agent.rfind("if(!followable||!captureMayFollow(error.what()))throw;"), tiles = agent.find("tiled=losslessStreamTick("), video = agent.find("if(decision.submit)encoder.encode(encoderInput,", tiles);
  require(count(agent, "if(!followable||!captureMayFollow(error.what()))throw;") == 2 && tiles != std::string::npos && video != std::string::npos && tiles < video && video < follows, "A device that went away under the tiles or the encoder ends the stream");
  const auto start = service.find("\"worker.v2.start\""), warm = service.find("worker.warmMedia(", start), change = service.find("displayV2->start(", start);
  require(count(agent, "captureService_.begin(openCaptureService); captureDevices_.warm(audio);") == 1, "The warm-up no longer keeps Windows' capture service up");
  require(start != std::string::npos && warm != std::string::npos && change != std::string::npos && warm < change, "A single-output start no longer warms media before its display change");
}
}  // namespace
int main() {
  try {
    // As in the session worker: one multithreaded apartment for the whole process. C++/WinRT keeps the capture item's
    // factory for the process, and it is gone with the apartment it was made in.
    Runtime runtime;
    handOver(); wgcTriesKeepTheDevice(); warmUp(); supportCache(); realDevice(); holdsTheCaptureService(); callSites();
    std::cout << "{\"kind\":\"fast-start\",\"checks\":" << checks << ",\"captured\":false,\"displayChanged\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "Fast start: " << error.what() << '\n'; return 1; }
}
