#pragma once
// Warm media start (field data: a stream's media start, hostMediaMs,
// p50 323 / p90 772 ms; a resize restart's capture start 181 ms of 194).
// A stream's session worker is a fresh process, so its first capture loaded
// the D3D11 driver and Windows Graphics Capture, and its audio thread the
// loopback endpoint, only after the display was ready; and every resize
// restart released the capture's D3D11 device and created a new one.
//
// CaptureDevices holds one device for the next capture of this worker:
//  - warm(): while the display is prepared, its own thread creates the device
//    a capture will create after that change (createWarmCaptureDevice: the GPU
//    the virtual display is asked to render on, hardware, BGRA) and loads
//    Windows Graphics Capture, then opens and closes the loopback endpoint and,
//    beside it, one small encoder on that device (encoder-warm-v1, media.hpp).
//    None of this depends on the prepared display; nothing is captured.
//    A graphics card may have room for one encoder only, so the two never stand
//    beside each other: the stream's own open waits in awaitEncoder(), and no
//    encoder is warmed for a capture already waiting in take().
//  - keep(): a capture leaves its device for the next capture (a resize
//    restart, an encode-scale rebuild) instead of releasing it.
//  - take(): the next capture's device, handed out only when it was not
//    removed and is still on the adapter a new device would be created on now
//    (the first DXGI adapter). Otherwise empty: the capture creates its own
//    exactly as before, WARP fallback included.
// A failed or late warm-up only means the start is as cold as before.
// lastTake() says which it was (the start record's "warm", media_start_stages.hpp).
#include "capture_wgc_retry.hpp"
#include "media.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

struct ID3D11Device;

namespace host {
struct CaptureDeviceAccess {
  std::function<std::shared_ptr<ID3D11Device>()> create;
  std::function<std::optional<uint64_t>(ID3D11Device*)> adapter;  // the device's adapter
  std::function<std::optional<uint64_t>()> current;               // where a new device would be created now
  std::function<bool(ID3D11Device*)> removed;
  std::function<void(ID3D11Device*)> warmCapture;                 // optional
  std::function<void()> warmAudio;                                // optional
  std::function<void(ID3D11Device*)> warmEncoder;                 // optional; runs while the device may be in use already
};
// A capture waits at most this long for a warm-up still creating its device;
// then it creates its own, as before.
inline constexpr std::chrono::milliseconds captureDeviceWarmWait{2000};
// What a take() answered: no device was held (no warm-up, or it failed); the held
// device was handed on; it was removed, or that could not be read; it sits on
// another adapter than a new device would be created on now, or an adapter could
// not be read; the warm-up was still creating it when the wait ended.
inline constexpr uint32_t captureTakeNone = 0, captureTakeHanded = 1, captureTakeRemoved = 2, captureTakeOtherAdapter = 3, captureTakeLate = 4;

class CaptureDevices {
 public:
  using Device = std::shared_ptr<ID3D11Device>;
  explicit CaptureDevices(CaptureDeviceAccess access, std::chrono::milliseconds wait = captureDeviceWarmWait) : access_(std::move(access)), wait_(wait) {}
  ~CaptureDevices() { join(); }
  CaptureDevices(const CaptureDevices&) = delete;
  CaptureDevices& operator=(const CaptureDevices&) = delete;
  // Starts the warm-up unless one runs or a device is already held. `audio`:
  // the stream asked for audio, so its loopback endpoint is opened too.
  void warm(bool audio) {
    {
      std::lock_guard lock(mutex_);
      if (creating_ || device_) return;
    }
    join();
    std::lock_guard lock(mutex_);
    if (creating_ || device_) return;
    creating_ = true; const uint64_t started = generation_;
    try {
      thread_ = std::thread([this, audio, started] {
        Device created; bool encoding = false;
        try { if (access_.create) created = access_.create(); } catch (...) { created.reset(); }
        try { if (access_.warmCapture && created) access_.warmCapture(created.get()); } catch (...) {}
        {
          std::lock_guard guard(mutex_);
          // A keep() or take() since the start wins; this device is dropped.
          if (!device_ && generation_ == started) { encoding = encoderWarming_ = created && access_.warmEncoder && !taking_; device_ = created; }
          creating_ = false;
        }
        ready_.notify_all();
        // Both only load something; the capture may already run beside them.
        std::thread encoder;
        auto warmEncoder = [this, device = encoding ? created : Device{}]() mutable {
          try { access_.warmEncoder(device.get()); } catch (...) {}
          device.reset();
          { std::lock_guard guard(mutex_); encoderWarming_ = false; }
          ready_.notify_all();
        };
        created.reset();
        if (encoding) try { encoder = std::thread(std::move(warmEncoder)); } catch (...) { std::lock_guard guard(mutex_); encoderWarming_ = false; }
        try { if (audio && access_.warmAudio) access_.warmAudio(); } catch (...) {}
        if (encoder.joinable()) encoder.join();
      });
    } catch (...) { creating_ = false; }
  }
  void keep(Device device) {
    { std::lock_guard lock(mutex_); device_ = std::move(device); ++generation_; }
    ready_.notify_all();
  }
  Device take() {
    Device device; bool finished = true;
    {
      std::unique_lock lock(mutex_);
      ++taking_; finished = ready_.wait_for(lock, wait_, [this] { return !creating_; }); --taking_;
      device = std::move(device_); device_.reset(); ++generation_;
    }
    if (!device) { lastTake_ = finished ? captureTakeNone : captureTakeLate; return {}; }
    try {
      if (!access_.removed || access_.removed(device.get())) { lastTake_ = captureTakeRemoved; return {}; }
      const auto mine = access_.adapter ? access_.adapter(device.get()) : std::nullopt;
      const auto now = access_.current ? access_.current() : std::nullopt;
      if (!mine || !now || *mine != *now) { lastTake_ = captureTakeOtherAdapter; return {}; }
    } catch (...) { lastTake_ = captureTakeRemoved; return {}; }
    lastTake_ = captureTakeHanded;
    return device;
  }
  // Before the stream opens its own encoder: waits for the one being warmed to be closed again, within the same
  // bound as take(). Opening beside it would gain nothing (the driver loads once), and on a card without room for
  // both the stream would be left with the CPU's encoder.
  bool awaitEncoder() {
    std::unique_lock lock(mutex_);
    return ready_.wait_for(lock, wait_, [this] { return !encoderWarming_; });
  }
  // The most recent take()'s answer (captureTake*).
  uint32_t lastTake() const { return lastTake_; }
  void clear() { keep({}); }
  bool holding() { std::lock_guard lock(mutex_); return bool(device_); }
  // Waits for a warm-up thread (it may still be opening the audio endpoint).
  void join() { if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join(); }
 private:
  CaptureDeviceAccess access_; std::chrono::milliseconds wait_;
  std::mutex mutex_; std::condition_variable ready_;
  Device device_; bool creating_ = false, encoderWarming_ = false; int taking_ = 0;  // taking_: captures waiting in take()
  std::atomic<uint32_t> lastTake_{captureTakeNone};
  // Bumped by keep() and take(): a warm-up started before them does not store.
  uint64_t generation_ = 0;
  std::thread thread_;
};
// A stream start's or a resize's tries before its encoder opens (wgcStartRetries, capture_wgc_retry.hpp). Each
// builds the capture again on the device its first build was given, handed on by keep() and take(): a removed
// device, or one no longer on the adapter a new device would be made on, is not (the capture makes its own then,
// as before). WGC fails in making the monitor's item while Windows still applies a mode, not in the device, and on
// the same device the encoder opened beside the first build (encoder_early.hpp) stands. Field 12-17: each try made
// a new device (take() had nothing left), so that encoder was dropped and opened again (311 ms after 2091 ms of
// tries). A capture left on GDI keeps no device of its own (sharedDevice()), so the caller holds this one.
template <class OnGdi, class Stop, class Sleep, class Build, class Note>
void retryWgcOnDevice(CaptureDevices& devices, CaptureDevices::Device device, OnGdi onGdi, Stop stop, Sleep sleep, Build build, Note note) {
  note();
  for (const auto wait : wgcStartRetries) {
    if (!onGdi() || stop()) break;
    sleep(wait);
    devices.keep(std::move(device)); device = devices.take();
    build(device);
    note();
  }
}
// The worker's devices: media.cpp's own capture device creation and checks.
inline CaptureDeviceAccess windowsCaptureDeviceAccess() {
  // Two threads use the device once it is handed on, the stream's and warmGpuEncoder's: its context is serialized before.
  return {createWarmCaptureDevice, captureDeviceAdapter, defaultCaptureAdapter, captureDeviceRemoved,
    [](ID3D11Device* device) { shareCaptureDevice(device); warmCaptureRuntime(device); }, warmLoopbackAudio, warmGpuEncoder};
}
}  // namespace host
