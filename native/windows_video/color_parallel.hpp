#pragma once
#include "color.hpp"
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace multitap::video {
// The NV12 -> RGBA conversion of a decoded picture in bands of rows, on the calling thread and a few
// persistent helper threads. Every band is nv12ToRgbaRows of its own rows, so the picture is the one a
// single thread makes, byte for byte.
//
// Why: the Windows app decodes on the CPU (remote_decoder.cpp) and converts each picture on the decoding
// thread, and that thread's busy share decides how high the stream's frame rate may go (the Host's
// EncodeScaleController steps a rate up only while the client's decoder stays within 70 % at it). Field
// 2026-11-30, a 120 fps game at 1920x1080 to a 180 Hz display: 5.1 ms a picture, 63 % busy at 120, so 144
// was never tried. Measured on the development desktop (slice_decode_benchmark.cpp): the decoder 2.7 ms and
// this conversion 1.2 ms of a 1080p picture.
class ParallelNv12ToRgba {
 public:
  // `helpers`: threads beside the caller (0: the caller alone, as before).
  explicit ParallelNv12ToRgba(unsigned helpers) {
    threads_.reserve(helpers);
    for (unsigned n = 0; n < helpers; ++n) threads_.emplace_back([this, n] { loop(n); });
  }
  ~ParallelNv12ToRgba() {
    { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; }
    wake_.notify_all();
    for (auto& thread : threads_) thread.join();
  }
  ParallelNv12ToRgba(const ParallelNv12ToRgba&) = delete;
  ParallelNv12ToRgba& operator=(const ParallelNv12ToRgba&) = delete;
  // Helpers for a processor with `logical` logical processors: about a quarter of them, at most three, so the
  // decoder, the presentation and the network keep theirs.
  static unsigned helpersFor(unsigned logical) { return logical >= 8 ? std::min(3u, logical / 4) : logical >= 4 ? 1u : 0u; }
  unsigned helpers() const { return unsigned(threads_.size()); }

  // Not reentrant: one picture at a time (the decoding thread).
  void convert(const uint8_t* nv12, uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride, uint32_t planeHeight, bool bt709, bool fullRange) {
    const uint32_t bands = uint32_t(threads_.size()) + 1;
    if (bands == 1 || height < 64) { nv12ToRgbaRows(nv12, rgba, width, height, stride, planeHeight, bt709, fullRange, 0, height); return; }
    // Even band starts keep a band's chroma rows its own (not required, each row reads its own).
    const uint32_t step = (((height + bands - 1) / bands) + 1) & ~1u;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      job_ = Job{nv12, rgba, width, height, stride, planeHeight, bt709, fullRange, step};
      pending_ = uint32_t(threads_.size()); ++generation_;
    }
    wake_.notify_all();
    const uint32_t first = std::min(height, step * (bands - 1));
    nv12ToRgbaRows(nv12, rgba, width, height, stride, planeHeight, bt709, fullRange, first, height);
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [this] { return pending_ == 0; });
  }

 private:
  struct Job { const uint8_t* nv12 = nullptr; uint8_t* rgba = nullptr; uint32_t width = 0, height = 0, stride = 0, planeHeight = 0; bool bt709 = false, fullRange = false; uint32_t step = 0; };
  void loop(unsigned index) {
    uint64_t seen = 0;
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
      if (stop_) return;
      seen = generation_;
      const Job job = job_;
      lock.unlock();
      const uint32_t first = std::min(job.height, job.step * index), end = std::min(job.height, first + job.step);
      if (first < end) nv12ToRgbaRows(job.nv12, job.rgba, job.width, job.height, job.stride, job.planeHeight, job.bt709, job.fullRange, first, end);
      lock.lock();
      if (--pending_ == 0) done_.notify_all();
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  Job job_;
  uint64_t generation_ = 0;
  uint32_t pending_ = 0;
  bool stop_ = false;
  std::vector<std::thread> threads_;
};
}
