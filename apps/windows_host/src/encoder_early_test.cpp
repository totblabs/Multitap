// encoder_early.hpp: the encoder opened beside the capture's build. The open's own
// thread, what stands and what is opened again, and the worker's call sites. No
// encoder, capture or GPU: the open is a stand-in and the devices are addresses.
#include "encoder_early.hpp"
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
using namespace host;
namespace {
int checks = 0;
void require(bool value, const char* reason) { ++checks; if (!value) throw std::runtime_error(reason); }
int objects[4]{};
ID3D11Device* device(int index) { return reinterpret_cast<ID3D11Device*>(&objects[index]); }
bool waitFor(const std::atomic<bool>& flag) {
  for (int i = 0; i < 5000 && !flag; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return flag;
}

void starts() {
  {  // Nothing to open early without a device and its adapter.
    std::atomic<int> ran{0}; const auto open = [&] { ++ran; };
    EarlyEncoderOpen none; none.begin(std::nullopt, device(0), open);
    EarlyEncoderOpen zero; zero.begin(uint64_t(0), device(0), open);
    EarlyEncoderOpen noDevice; noDevice.begin(uint64_t(7), nullptr, open);
    EarlyEncoderOpen noOpen; noOpen.begin(uint64_t(7), device(0), {});
    EarlyEncoderOpen unused;
    require(!none.started() && !zero.started() && !noDevice.started() && !noOpen.started() && !unused.started(), "An open started without a device, an adapter or an open");
    require(none.settled(uint64_t(7), device(0)) == earlyOpenNone && zero.settled(uint64_t(7), device(0)) == earlyOpenNone && noDevice.settled(uint64_t(7), device(0)) == earlyOpenNone
      && noOpen.settled(uint64_t(7), device(0)) == earlyOpenNone && unused.settled(uint64_t(7), device(0)) == earlyOpenNone && ran == 0 && unused.openMs() == 0, "An open that never started gave an answer");
  }
  {  // The open runs on its own thread while the caller builds its capture: without settled() being called.
    std::atomic<bool> running{false}, release{false}; std::thread::id ranOn;
    EarlyEncoderOpen early;
    early.begin(uint64_t(7), device(1), [&] { ranOn = std::this_thread::get_id(); running = true; while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1)); });
    require(early.started() && waitFor(running), "The open did not run beside its caller");
    release = true;
    require(early.settled(uint64_t(7), device(1)) == earlyOpenUsed && ranOn != std::this_thread::get_id(), "An open on the capture's own device and adapter does not stand");
  }
  {  // settled() waits for an open still running, and openMs() is the open's own time.
    std::atomic<bool> done{false};
    EarlyEncoderOpen early;
    early.begin(uint64_t(7), device(1), [&] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); done = true; });
    const auto answer = early.settled(uint64_t(7), device(1));
    require(done && answer == earlyOpenUsed && early.openMs() >= 55 && early.openMs() < 5000, "settled() did not wait for the open, or its time is not the open's");
  }
  {  // Only the first begin() starts one.
    std::atomic<int> ran{0};
    EarlyEncoderOpen early;
    early.begin(uint64_t(7), device(1), [&] { ++ran; });
    early.begin(uint64_t(9), device(2), [&] { ran += 10; });
    require(early.settled(uint64_t(7), device(1)) == earlyOpenUsed && ran == 1, "A second begin() started another open or replaced the first one's device");
  }
}

void doesNotStand() {
  {  // An open that threw: the caller opens as before, where its failure is reported.
    EarlyEncoderOpen early;
    early.begin(uint64_t(7), device(1), [] { throw std::runtime_error("no encoder"); });
    require(early.settled(uint64_t(7), device(1)) == earlyOpenFailed, "A failed open stands");
  }
  {  // The capture is not on the expected device or adapter, or has no GPU device (GDI, WARP).
    const auto answer = [](std::optional<uint64_t> adapter, ID3D11Device* captured) {
      EarlyEncoderOpen early; early.begin(uint64_t(7), device(1), [] {});
      return early.settled(adapter, captured);
    };
    require(answer(uint64_t(7), device(2)) == earlyOpenOtherDevice, "An open for another device stands (a capture built again on its own device)");
    require(answer(uint64_t(9), device(1)) == earlyOpenOtherDevice, "An open for another adapter stands");
    require(answer(std::nullopt, nullptr) == earlyOpenOtherDevice && answer(uint64_t(7), nullptr) == earlyOpenOtherDevice && answer(std::nullopt, device(1)) == earlyOpenOtherDevice,
      "An open stands for a capture without a GPU device");
    require(earlyOpenMax == 3 && earlyOpenNone == 0 && earlyOpenUsed == 1, "The record's values");
  }
  {  // Leaving without settled() (the capture's build threw) waits for the open: what it made is still the caller's to drop.
    std::atomic<bool> done{false};
    {
      EarlyEncoderOpen early;
      early.begin(uint64_t(7), device(1), [&] { std::this_thread::sleep_for(std::chrono::milliseconds(40)); done = true; });
    }
    require(done, "An open outlived the start that began it");
  }
}

std::string code(const char* path) {
  std::ifstream file(path); std::string line, text;
  while (std::getline(file, line)) { const auto at = line.find("//"); text += (at == std::string::npos ? line : line.substr(0, at)) + '\n'; }
  return text;
}
size_t count(const std::string& text, const std::string& needle) { size_t n = 0; for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n; return n; }
// The worker's start (no encoder can be opened here).
void callSites() {
  const auto agent = code(MULTITAP_AGENT_SOURCE);
  const auto at = [&](const char* text) { return agent.find(text); };
  const auto slots = at("std::optional<Capture> captureSlot; std::optional<Encoder> encoderSlot;"), keep = at("keepCaptureDevice{captureDevices_,captureSlot};"), early = at("EarlyEncoderOpen earlyEncoder;");
  require(slots != std::string::npos && keep != std::string::npos && early != std::string::npos && slots < early && keep < early,
    "The early open is not declared after the capture and encoder it works on (its thread must end before they go)");
  const auto take = at("auto warmDevice=captureDevices_.take();"), begin = at("earlyEncoder.begin("), build = at("captureSlot.emplace(width, height, startRect, std::move(warmDevice));");
  require(take != std::string::npos && begin != std::string::npos && build != std::string::npos && take < begin && begin < build && count(agent, "earlyEncoder.begin(") == 1,
    "The encoder's open does not start between the device's hand-over and the capture's build");
  // Two threads use the device once the open has begun: its context is serialized before that.
  const auto shared = at("shareCaptureDevice(warmDevice.get());");
  require(shared != std::string::npos && take < shared && shared < begin && count(agent, "shareCaptureDevice(") == 1,
    "The handed-over device is not made safe for two threads before the encoder's open begins on it");
  const auto retried = at("retryWgcStart(startRect,std::move(startDevice));"), settled = at("earlyEncoder.settled(capture.adapterLuid(),capture.gpuDevice())");
  require(retried != std::string::npos && settled != std::string::npos && retried < settled && count(agent, "earlyEncoder.settled(") == 1,
    "The early open is not judged against the capture as it is after its WGC retries");
  // What does not stand is dropped and opened as before, with the capture's own values.
  const auto again = at("encoderSlot.reset();captureDevices_.awaitEncoder();encoderSlot.emplace(width, height, fps, applied,EncoderTuning{},EncoderBackend::automatic,capture.adapterLuid(),capture.gpuDevice());");
  require(again != std::string::npos && settled < again && count(agent, "encoderSlot.emplace(width, height, fps, applied,EncoderTuning{},EncoderBackend::automatic,") == 2,
    "An early open that does not stand is not replaced by the open the start always made");
  // media_warmup.hpp: neither of the two opens stands beside the encoder being warmed.
  require(count(agent, "captureDevices_.awaitEncoder();encoderSlot.emplace(") == 2, "A start opens its encoder beside the one being warmed");
}
}  // namespace
int main() {
  try {
    starts(); doesNotStand(); callSites();
    std::cout << "{\"kind\":\"encoder-early\",\"checks\":" << checks << ",\"encoderOpened\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "Encoder early open: " << error.what() << '\n'; return 1; }
}
