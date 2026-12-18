// RemoteEngine::Quiesce (Stop, a resize's held picture, a closed window) and
// an idle decode worker: a stop that lands between the worker's idle check
// and its wait must still end the worker, or Stop waits for ever and the
// whole app stops responding. The worker is held right there through the
// test-only wait hook (MULTITAP_ENGINE_WAIT_HOOK) while another thread stops
// the engine; Stop has to return. Real engine and CPU decoder; no media, VM,
// relay, display or audio device. `rounds=N` (default 3).
#include "remote_engine.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>

namespace {
struct Registrar final : flutter::TextureRegistrar {
  std::mutex mutex;
  std::map<int64_t, flutter::TextureVariant*> textures;
  int64_t next = 0;
  int64_t RegisterTexture(flutter::TextureVariant* texture) override {
    std::lock_guard<std::mutex> lock(mutex);
    textures.emplace(++next, texture);
    return next;
  }
  bool MarkTextureFrameAvailable(int64_t) override { return true; }
  void UnregisterTexture(int64_t id, std::function<void()> callback) override {
    { std::lock_guard<std::mutex> lock(mutex); textures.erase(id); }
    if (callback) callback();
  }
  bool UnregisterTexture(int64_t id) override { UnregisterTexture(id, {}); return true; }
};

HANDLE inside = nullptr;
std::atomic<bool> armed{false};

// The worker found nothing to do and holds the engine's lock: keep it there,
// before its wait, long enough for the stop on the other thread to land.
void HoldBeforeWait() {
  if (!armed.exchange(false)) return;
  SetEvent(inside);
  Sleep(300);
}
}  // namespace

int main(int argc, char** argv) {
  unsigned rounds = 3;
  for (int i = 1; i < argc; ++i)
    if (std::strncmp(argv[i], "rounds=", 7) == 0) rounds = unsigned(std::strtoul(argv[i] + 7, nullptr, 10));
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 3;
  inside = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!inside) return 3;
  multitap::engine_wait_hook = HoldBeforeWait;
  for (unsigned round = 1; round <= rounds; ++round) {
    Registrar registrar;
    multitap::RemoteEngine engine(&registrar);
    ResetEvent(inside);
    armed = true;
    if (engine.Start(640, 360, false) < 0) {
      std::cerr << "FAIL: the engine did not start\n";
      return 1;
    }
    if (WaitForSingleObject(inside, 10000) != WAIT_OBJECT_0) {
      std::cerr << "FAIL: the worker never went idle\n";
      return 1;
    }
    std::atomic<bool> stopped{false};
    const auto began = std::chrono::steady_clock::now();
    std::thread stopper([&] {
      engine.Stop();
      stopped = true;
    });
    while (!stopped && std::chrono::steady_clock::now() - began < std::chrono::seconds(5)) Sleep(20);
    if (!stopped) {
      std::cerr << "FAIL: round " << round << ": Stop did not return within 5 s (the worker missed the stop)\n";
      std::cerr.flush();
      TerminateProcess(GetCurrentProcess(), 2);
    }
    stopper.join();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    std::cout << "round " << round << ": Stop returned after " << ms << " ms\n";
  }
  multitap::engine_wait_hook = nullptr;
  CloseHandle(inside);
  std::cout << "PASS engine_quiesce_smoke\n";
  return 0;
}
