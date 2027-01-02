#pragma once
#include "gpu_h264.hpp"
#include "refresh_ceiling.hpp"
#include <cstdio>
#include <future>
#include <mutex>

namespace host {
// Test the configured encoder at the current output sizes, holding both
// encoder instances together for a dual desktop. One verified IDR is enough
// to establish format support. The capture loop measures sustained load.
// What is told from the measurements, and when one runs: refresh_ceiling.hpp.
class StreamRefreshProbe {
 public:
  using Shapes = RefreshCeiling::Shapes;
  // The file a service start takes the last answer from and the journal's row: whoever owns the probe gives them.
  struct Outside {
    std::function<std::optional<RefreshCeiling::Saved>()> load;
    std::function<void(const RefreshCeiling::Saved&)> save;
    std::function<void(uint32_t stage, bool ok, int rate, int previous)> record;
  };

  explicit StreamRefreshProbe(Outside outside = {}) : ceiling_(hooks(std::move(outside))) {}
  ~StreamRefreshProbe() { yieldToStream(); }

  // `shapes`: the sizes of the displays now, empty when they cannot be read. A measurement starts only when idle
  // and with one or two sizes; what is known is told either way.
  int maximum(const Shapes& shapes, bool idle) {
    const auto selection = gpu::configuredSelection();
    if (!selection.valid || selection.mode == gpu::Mode::disabled) return 60;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    std::lock_guard lock(mutex_);
    return ceiling_.maximum({int(selection.mode), selection.adapterLuid}, shapes, idle && !shapes.empty() && shapes.size() <= 2, now);
  }

  void yieldToStream() {
    std::lock_guard lock(mutex_);
    ceiling_.yieldToStream();
  }

  // amf-rate-v1: who coded the pictures of a stream (RefreshCeiling::coded).
  void coded(bool card) {
    const auto selection = gpu::configuredSelection();
    if (!selection.valid || selection.mode == gpu::Mode::disabled) return;
    std::lock_guard lock(mutex_);
    ceiling_.coded({int(selection.mode), selection.adapterLuid}, card);
  }

  // The cards the choice resolves to: vendor, device and a hash of the adapter's name, which on a virtual GPU
  // carries its profile. Empty when there is none or the inventory cannot be read.
  static std::string adapterSignature(const gpu::Selection& selection) noexcept {
    try {
      std::vector<std::string> cards;
      for (const auto& adapter : gpu::orderedCandidates(gpu::enumerateAdapters(), selection)) {
        uint32_t name = 2166136261u;
        for (const unsigned char c : adapter.description) name = (name ^ c) * 16777619u;
        char text[32];
        std::snprintf(text, sizeof(text), "%04x:%04x:%08x", unsigned(adapter.vendorId & 0xffff), unsigned(adapter.deviceId & 0xffff), unsigned(name));
        cards.emplace_back(text);
      }
      std::sort(cards.begin(), cards.end());
      std::string out;
      for (const auto& card : cards) { if (!out.empty()) out += ';'; out += card; }
      return out;
    } catch (...) { return {}; }
  }

  static int supportedRate(const Shapes& shapes, const gpu::Selection& selection, const std::atomic_bool* stop = nullptr) {
    Runtime runtime;
    if (shapes.empty() || shapes.size() > 2 || gpu::orderedCandidates(gpu::enumerateAdapters(), selection).empty()) return 60;
    if (RefreshCeiling::onlyAmd(adapterSignature(selection))) return 60;
    std::vector<std::vector<uint8_t>> samples;
    for (const auto& [width, height] : shapes) {
      validateFrameMemory(width, height, 0, 4);
      samples.emplace_back(size_t(width) * height * 3 / 2, uint8_t{128});
    }
    return RefreshCeiling::highest([&](int fps) {
      std::vector<std::unique_ptr<EncoderImplementation>> encoders;
      try {
        for (size_t i = 0; i < shapes.size(); ++i) {
          if (stop && stop->load()) throw std::runtime_error("Refresh probe interrupted by a stream");
          const auto [width, height] = shapes[i];
          auto encoder = gpu::createEncoder(width, height, fps, 8000000, selection);
          std::vector<Frame> frames;
          encoder->encode(samples[i].data(), 0, frames);
          if (frames.size() != 1 || !frames.front().key || !encoder->hardwareInfo().hardwareVerified)
            throw gpu::Failure(encoderGpuOutputContract, "Unverified GPU refresh probe");
          encoders.push_back(std::move(encoder));
        }
        return true;
      } catch (const gpu::Failure& error) {
        // A busy device, failure to encode, or lost adapter does not prove
        // that this rate is unsupported. Recheck transient failures later.
        if (error.code() != encoderGpuCapabilityUnsupported) throw;
        return false;
      }
    });
  }

 private:
  struct Measurement final : RefreshCeiling::Job {
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    std::future<RefreshCeiling::Answer> work;
    // The future waits for its thread; told to stop, that thread ends at its next encoder.
    ~Measurement() override { *stop = true; }
    bool ready() override { return work.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    RefreshCeiling::Answer take() override { return work.get(); }
    void cancel() override { *stop = true; }
    bool cancelled() const override { return stop->load(); }
  };
  static gpu::Selection selectionOf(const RefreshCeiling::Key& key) {
    gpu::Selection selection; selection.mode = gpu::Mode(key.mode); selection.adapterLuid = key.adapter; return selection;
  }
  static RefreshCeiling::Hooks hooks(Outside outside) {
    RefreshCeiling::Hooks hooks;
    hooks.start = [](const RefreshCeiling::Key& key, const Shapes& shapes) -> std::unique_ptr<RefreshCeiling::Job> {
      auto job = std::make_unique<Measurement>();
      job->work = std::async(std::launch::async, [shapes, selection = selectionOf(key), stop = job->stop] {
        RefreshCeiling::Answer answer;
        answer.adapters = adapterSignature(selection);
        if (answer.adapters.empty()) { answer.absent = true; return answer; }
        answer.rate = supportedRate(shapes, selection, stop.get());
        return answer;
      });
      return job;
    };
    hooks.adapters = [](const RefreshCeiling::Key& key) { return adapterSignature(selectionOf(key)); };
    hooks.load = std::move(outside.load); hooks.save = std::move(outside.save); hooks.record = std::move(outside.record);
    return hooks;
  }
  std::mutex mutex_;
  RefreshCeiling ceiling_;
};
}
