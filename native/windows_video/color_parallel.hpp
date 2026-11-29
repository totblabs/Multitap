#pragma once
#include "color.hpp"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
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
//
// A busy PC must not make it slower than one thread: the bands are taken, not assigned. The caller takes
// bands like a helper and does every band no helper has started; it waits only for bands a helper is
// already converting. Helpers run at the caller's thread priority (the decoding thread's: a helper left at
// normal priority behind other work would otherwise hold it). Field 2026-11-30 (app 1.1.48, before this):
// on the viewing PC the decoding thread itself stopped for about 0.5 s seven times in one morning while
// video kept arriving (the decoder's queue full, one picture decoded): a PC busy with something else.
class ParallelNv12ToRgba {
 public:
  // `helpers`: threads beside the caller (0: the caller alone, as before).
  explicit ParallelNv12ToRgba(unsigned helpers) {
    threads_.reserve(helpers);
    for (unsigned n = 0; n < helpers; ++n) threads_.emplace_back([this] { loop(); });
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
  static unsigned helpersFor(unsigned logical) { return logical >= 8 ? (std::min)(3u, logical / 4) : logical >= 4 ? 1u : 0u; }
  unsigned helpers() const { return unsigned(threads_.size()); }
  // Tests: the priority helper `index` runs at; a delay before a helper takes its first band (a busy PC).
  int helperPriority(unsigned index) { return GetThreadPriority(static_cast<HANDLE>(threads_.at(index).native_handle())); }
  static inline std::atomic<unsigned> testHelperDelayMs{0};
  // Bands of the last picture the caller converted itself (tests).
  uint32_t callerBands() const { return callerBands_; }

  // Not reentrant: one picture at a time (the decoding thread).
  void convert(const uint8_t* nv12, uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride, uint32_t planeHeight, bool bt709, bool fullRange) {
    callerBands_ = 0;
    if (threads_.empty() || height < 64) { nv12ToRgbaRows(nv12, rgba, width, height, stride, planeHeight, bt709, fullRange, 0, height); callerBands_ = 1; return; }
    followPriority();
    // Twice as many bands as threads: a helper that starts late leaves bands the others take.
    const uint32_t bands = uint32_t(threads_.size() + 1) * 2;
    // Even band starts keep a band's chroma rows its own (not required, each row reads its own).
    const uint32_t step = (((height + bands - 1) / bands) + 1) & ~1u;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      job_ = Job{nv12, rgba, width, height, stride, planeHeight, bt709, fullRange, step, bands};
      next_ = 0; running_ = 0; ++generation_;
    }
    wake_.notify_all();
    const uint64_t generation = generation_;
    for (uint32_t band; take(generation, band);) { convertBand(job_, band); finish(); ++callerBands_; }
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [this] { return running_ == 0; });
  }

 private:
  struct Job { const uint8_t* nv12 = nullptr; uint8_t* rgba = nullptr; uint32_t width = 0, height = 0, stride = 0, planeHeight = 0; bool bt709 = false, fullRange = false; uint32_t step = 0, bands = 0; };
  static void convertBand(const Job& job, uint32_t band) {
    const uint32_t first = (std::min)(job.height, job.step * band), end = (std::min)(job.height, first + job.step);
    if (first < end) nv12ToRgbaRows(job.nv12, job.rgba, job.width, job.height, job.stride, job.planeHeight, job.bt709, job.fullRange, first, end);
  }
  // A band of picture `generation`, if one is left; it counts as running until finish().
  bool take(uint64_t generation, uint32_t& band) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (generation != generation_ || next_ >= job_.bands) return false;
    band = next_++; ++running_;
    return true;
  }
  void finish() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (--running_ == 0 && next_ >= job_.bands) done_.notify_all();
  }
  void followPriority() {
    const int priority = GetThreadPriority(GetCurrentThread());
    if (priority == THREAD_PRIORITY_ERROR_RETURN || priority == priority_) return;
    priority_ = priority;
    for (auto& thread : threads_) SetThreadPriority(static_cast<HANDLE>(thread.native_handle()), priority);
  }
  void loop() {
    uint64_t seen = 0;
    for (;;) {
      Job job; uint64_t generation = 0;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [&] { return stop_ || generation_ != seen; });
        if (stop_) return;
        seen = generation = generation_; job = job_;
      }
      if (const unsigned delay = testHelperDelayMs.load()) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
      for (uint32_t band; take(generation, band);) { convertBand(job, band); finish(); }
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  Job job_;
  uint64_t generation_ = 0;
  uint32_t next_ = 0, running_ = 0, callerBands_ = 0;
  int priority_ = THREAD_PRIORITY_NORMAL;
  bool stop_ = false;
  std::vector<std::thread> threads_;
};
}
