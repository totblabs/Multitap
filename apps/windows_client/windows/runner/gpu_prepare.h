#ifndef MULTITAP_GPU_PREPARE_H_
#define MULTITAP_GPU_PREPARE_H_
#include "gpu_video.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>

namespace multitap {
// gpu-prepare-v1: what a stream needs of the graphics card, made by a thread of
// its own while the session waits for its stream information: the device(s)
// gpu::Select picks, the compiled shaders and the first conversion on them.
//  - The start of a stream runs on the thread that draws every window of the
//    app. A graphics driver that is busy takes seconds for a first device, and
//    all windows stand still until it answers.
//  - The devices are kept here until the start has run, which finds them in
//    the cache of gpu::Device::Create.
//  - Until Done() a start must not ask for the graphics card: Create's cache is
//    locked while a device is being made, so it would wait as long. The app
//    then starts that stream on the CPU path (NativeRemoteMedia).
//  - The thread holds this object, so a window that closes waits for nothing.
class GpuPreparation {
 public:
  // `work` runs on the thread and returns what to keep.
  using Work = std::function<gpu::Selection()>;
  // Null: no thread; the start then makes everything itself.
  static std::shared_ptr<GpuPreparation> Begin(Work work) {
    auto made = std::make_shared<GpuPreparation>();
    try {
      std::thread([made, work = std::move(work)] {
        const auto began = std::chrono::steady_clock::now();
        try { made->kept_ = work(); } catch (...) { made->kept_ = {}; }
        made->ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
        made->done_ = true;
      }).detach();
    } catch (...) { return {}; }
    return made;
  }
  // A stream of width x height on `options`: every step its start takes on the card.
  static gpu::Selection Select(IDXGIAdapter* adapter, uint32_t width, uint32_t height, const gpu::SelectionOptions& options) {
    auto selection = gpu::Select(adapter, width, height, options);
    if (selection.render) { gpu::Converter converter(selection.render); gpu::ConversionSelfTest(converter); }
    return selection;
  }
  bool Done() const { return done_.load(); }
  int64_t Ms() const { return done_.load() ? ms_ : -1; }

 private:
  std::atomic<bool> done_{false};
  int64_t ms_ = -1;       // written before done_
  gpu::Selection kept_;   // written before done_
};
}  // namespace multitap
#endif
