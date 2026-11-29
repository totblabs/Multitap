// native/windows_video/color_parallel.hpp: a picture converted in bands on helper threads is the picture one
// thread makes, byte for byte (every size, stride, plane height, matrix and range), and the bands save time.
// Pure: synthetic pixels, no decoder.
#include "../../../native/windows_video/color_parallel.hpp"
#include <chrono>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>
#include <algorithm>

namespace {
unsigned checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
}

int main() try {
  std::mt19937 random(20261130);
  struct Shape { uint32_t width, height, stride, planeHeight; };
  // Odd widths and heights, a stride and plane height beyond the picture (a decoder's coded size), small pictures
  // under the band minimum, and a 1080p one.
  const Shape shapes[] = {{1920, 1080, 1920, 1088}, {1921, 1081, 1952, 1096}, {64, 64, 64, 64}, {33, 17, 64, 32}, {2084, 1340, 2112, 1344}, {640, 63, 640, 64}, {7, 130, 16, 132}};
  for (const auto& s : shapes) {
    std::vector<uint8_t> nv12(size_t(s.stride) * s.planeHeight * 3 / 2 + s.stride);
    for (auto& b : nv12) b = uint8_t(random());
    for (const bool bt709 : {false, true}) for (const bool full : {false, true}) {
      std::vector<uint8_t> reference(size_t(s.width) * s.height * 4, 7);
      multitap::video::nv12ToRgba(nv12.data(), reference.data(), s.width, s.height, s.stride, s.planeHeight, bt709, full);
      for (const unsigned helpers : {0u, 1u, 2u, 3u, 4u}) {
        multitap::video::ParallelNv12ToRgba converter(helpers);
        std::vector<uint8_t> rgba(reference.size(), 9);
        for (int repeat = 0; repeat < 3; ++repeat) {
          converter.convert(nv12.data(), rgba.data(), s.width, s.height, s.stride, s.planeHeight, bt709, full);
          require(rgba == reference, "bands differ from one thread: " + std::to_string(s.width) + "x" + std::to_string(s.height) + " helpers " + std::to_string(helpers));
        }
      }
    }
  }
  // A busy PC: helpers that start late. The caller takes every band no helper has started, so the picture is
  // whole and exact long before the helpers wake, and no slower than one thread.
  {
    std::vector<uint8_t> nv12(1920 * 1088 * 3 / 2), reference(1920 * 1080 * 4), rgba(reference.size());
    for (auto& b : nv12) b = uint8_t(random());
    multitap::video::nv12ToRgba(nv12.data(), reference.data(), 1920, 1080, 1920, 1088, false, false);
    multitap::video::ParallelNv12ToRgba converter(3);
    multitap::video::ParallelNv12ToRgba::testHelperDelayMs = 300;
    const auto began = std::chrono::steady_clock::now();
    converter.convert(nv12.data(), rgba.data(), 1920, 1080, 1920, 1088, false, false);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    multitap::video::ParallelNv12ToRgba::testHelperDelayMs = 0;
    require(rgba == reference && converter.callerBands() == 8 && ms < 150, "late helpers held the caller (" + std::to_string(ms) + " ms, " + std::to_string(converter.callerBands()) + " bands)");
    // The next picture after they woke: bands shared again, still exact.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::fill(rgba.begin(), rgba.end(), uint8_t(0));
    converter.convert(nv12.data(), rgba.data(), 1920, 1080, 1920, 1088, false, false);
    require(rgba == reference, "the picture after late helpers differs");
  }
  // Helpers run at the caller's priority (the app's decoding thread runs above normal).
  {
    multitap::video::ParallelNv12ToRgba converter(2);
    std::vector<uint8_t> nv12(640 * 480 * 3 / 2, 128), rgba(640 * 480 * 4);
    const int before = GetThreadPriority(GetCurrentThread());
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    converter.convert(nv12.data(), rgba.data(), 640, 480, 640, 480, false, false);
    require(converter.helperPriority(0) == THREAD_PRIORITY_ABOVE_NORMAL && converter.helperPriority(1) == THREAD_PRIORITY_ABOVE_NORMAL, "helpers did not take the caller's priority");
    SetThreadPriority(GetCurrentThread(), before);
    converter.convert(nv12.data(), rgba.data(), 640, 480, 640, 480, false, false);
    require(converter.helperPriority(0) == before, "helpers did not follow the caller back");
  }
  require(multitap::video::ParallelNv12ToRgba::helpersFor(16) == 3 && multitap::video::ParallelNv12ToRgba::helpersFor(8) == 2 &&
          multitap::video::ParallelNv12ToRgba::helpersFor(4) == 1 && multitap::video::ParallelNv12ToRgba::helpersFor(2) == 0 && multitap::video::ParallelNv12ToRgba::helpersFor(0) == 0, "helpers for a processor");
  // Time at 1920x1080 (shown, not required: a loaded machine varies).
  std::vector<uint8_t> nv12(1920 * 1080 * 3 / 2), rgba(1920 * 1080 * 4);
  for (auto& b : nv12) b = uint8_t(random());
  std::printf("{\"kind\":\"color-parallel\",\"checks\":%u,\"ms1080p\":{", checks);
  for (const unsigned helpers : {0u, 1u, 2u, 3u}) {
    multitap::video::ParallelNv12ToRgba converter(helpers); std::vector<double> ms;
    for (int n = 0; n < 200; ++n) {
      const auto began = std::chrono::steady_clock::now();
      converter.convert(nv12.data(), rgba.data(), 1920, 1080, 1920, 1080, false, false);
      ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
    }
    std::sort(ms.begin(), ms.end());
    std::printf("%s\"helpers%u\":{\"p50\":%.2f,\"p95\":%.2f}", helpers ? "," : "", helpers, ms[ms.size() / 2], ms[ms.size() * 95 / 100]);
  }
  std::printf("}}\n");
  return 0;
} catch (const std::exception& error) { std::fprintf(stderr, "color parallel test failed: %s\n", error.what()); return 1; }
