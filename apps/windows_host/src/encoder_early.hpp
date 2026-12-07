#pragma once
// A stream start opens its encoder beside its capture's build instead of after it.
// Field 2026-12-07 (Host 1.1.59, a vGPU VM right after its display change): the
// capture's build took 275 ms and the encoder's open after it 148 ms, one after
// the other on one thread. Neither needs the other. The encoder opens on the
// capture's device and adapter, and with a device handed over (media_warmup.hpp
// take()) both are known before the capture exists.
//
// EarlyEncoderOpen runs `open` on its own thread for that device. When the capture
// is built, settled() waits for the open and says whether its result stands:
// `open` returned without throwing, and the capture really is on that adapter and
// device. A capture left on GDI or WARP, or built again on another device, has
// neither. In every other case the caller drops what `open` made and opens the
// encoder as before with the capture's own values, so a wrong guess costs the open
// it repeats and nothing else. Nothing here knows an Encoder.
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <thread>
#include <utility>

struct ID3D11Device;

namespace host {
// settled()'s answer, the start record's "early" (media_start_stages.hpp): no open
// was started; its encoder is the stream's; it threw; the capture is on another
// device or adapter, or on none.
inline constexpr uint32_t earlyOpenNone = 0, earlyOpenUsed = 1, earlyOpenFailed = 2, earlyOpenOtherDevice = 3;
inline constexpr uint32_t earlyOpenMax = earlyOpenOtherDevice;

class EarlyEncoderOpen {
 public:
  EarlyEncoderOpen() = default;
  ~EarlyEncoderOpen() { join(); }
  EarlyEncoderOpen(const EarlyEncoderOpen&) = delete;
  EarlyEncoderOpen& operator=(const EarlyEncoderOpen&) = delete;
  // Starts `open` for a capture expected on `device` of `adapter`. Nothing starts
  // without both, and only the first call starts one.
  void begin(std::optional<uint64_t> adapter, ID3D11Device* device, std::function<void()> open) {
    if (started_ || !adapter || !*adapter || !device || !open) return;
    adapter_ = *adapter; device_ = device;
    try {
      thread_ = std::thread([this, open = std::move(open)] {
        const auto began = std::chrono::steady_clock::now();
        try { open(); opened_ = true; } catch (...) { opened_ = false; }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        openMs_ = uint32_t(ms < 0 ? 0 : ms > 600000 ? 600000 : ms);
      });
      started_ = true;
    } catch (...) { started_ = false; }
  }
  // Waits for the open, then answers for a capture that is on `adapter` and `device`
  // (the capture's own adapterLuid() and gpuDevice(): empty and null without a GPU device).
  uint32_t settled(std::optional<uint64_t> adapter, ID3D11Device* device) {
    if (!started_) return earlyOpenNone;
    join();
    if (!opened_) return earlyOpenFailed;
    return adapter && *adapter == adapter_ && device && device == device_ ? earlyOpenUsed : earlyOpenOtherDevice;
  }
  bool started() const { return started_; }
  // The open's own time, once settled() has returned (0 when none ran).
  uint32_t openMs() const { return openMs_; }

 private:
  void join() { if (thread_.joinable()) thread_.join(); }
  // Written by the open's thread, read only after join().
  bool opened_ = false; uint32_t openMs_ = 0;
  bool started_ = false; uint64_t adapter_ = 0; ID3D11Device* device_ = nullptr;
  std::thread thread_;
};
}  // namespace host
