// part_clock.h (stall-part-v1: where the decoding thread's time goes) and
// screen_rate.h (the screen's refresh rate, read away from the picture threads).
#include "part_clock.h"
#include "screen_rate.h"
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
using namespace multitap;
using namespace std::chrono_literals;
namespace {
unsigned checks = 0;
void require(bool ok, const std::string& reason) { ++checks; if (!ok) throw std::runtime_error(reason); }
double since(std::chrono::steady_clock::time_point then) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - then).count(); }

void parts() {
  PartClock clock; clock.Restart();
  { const PartScope waiting(&clock, PartClock::waiting); std::this_thread::sleep_for(120ms); }
  auto reading = clock.Longest();
  require(reading.part == PartClock::waiting && reading.part_ms >= 115 && reading.cpu_ms < 60, "A wait was not the longest part");
  // Nested: the inner part's time is not the outer one's.
  clock.Restart();
  { const PartScope tiles(&clock, PartClock::tiles); std::this_thread::sleep_for(30ms);
    { const PartScope gpu(&clock, PartClock::gpu); std::this_thread::sleep_for(150ms); }
    std::this_thread::sleep_for(30ms);
    // Read inside a part that is still running.
    reading = clock.Longest(); }
  require(reading.part == PartClock::gpu && reading.part_ms >= 145, "A nested wait was given to the part around it: " + std::to_string(int(reading.part)));
  clock.Restart();
  { const PartScope compose(&clock, PartClock::compose); std::this_thread::sleep_for(100ms); reading = clock.Longest(); }
  require(reading.part == PartClock::compose && reading.part_ms >= 95, "The part that is still running was not counted");
  // A restart inside a part begins a new measurement and stays in the part.
  { const PartScope decoding(&clock, PartClock::decoding); std::this_thread::sleep_for(60ms); clock.Restart(); std::this_thread::sleep_for(20ms); reading = clock.Longest(); }
  require(reading.part == PartClock::decoding && reading.part_ms >= 15 && reading.part_ms < 60, "A restart kept the time before it, or left its part");
  // Work shows as processor time, a wait does not.
  clock.Restart();
  { const PartScope decoding(&clock, PartClock::decoding); const auto began = std::chrono::steady_clock::now(); volatile uint64_t spin = 0; while (since(began) < 250) spin = spin + 1; }
  reading = clock.Longest();
  require(reading.part == PartClock::decoding && reading.cpu_ms > 60, "A busy thread's processor time was not measured: " + std::to_string(reading.cpu_ms));
  { const PartScope nothing(nullptr, PartClock::gpu); }
}

void screenRate() {
  std::atomic<int> reads{0}; std::atomic<int64_t> now{144}; std::atomic<int> hold{0};
  {
    ScreenRate rate([&] { ++reads; if (hold) std::this_thread::sleep_for(std::chrono::milliseconds(hold.load())); return now.load(); }, 40ms);
    require(rate.Hz() == -1 || rate.Hz() == 144, "A rate before the first reading");
    for (int i = 0; i < 100 && rate.Hz() != 144; ++i) std::this_thread::sleep_for(5ms);
    require(rate.Hz() == 144, "The first reading did not arrive");
    now = 60;
    for (int i = 0; i < 100 && rate.Hz() != 60; ++i) std::this_thread::sleep_for(5ms);
    require(rate.Hz() == 60, "Another rate was not seen");
    // Nobody asks: the readings rest. The one asked for just now may still come.
    std::this_thread::sleep_for(150ms); const int rested = reads; std::this_thread::sleep_for(300ms);
    require(reads == rested, "The rate was read while nobody asked");
    now = 240;
    for (int i = 0; i < 100 && rate.Hz() != 240; ++i) std::this_thread::sleep_for(5ms);
    require(rate.Hz() == 240, "Asking again did not start the readings");
    // An answer that is held back holds back nobody who asks.
    hold = 400; now = 75; rate.Hz(); std::this_thread::sleep_for(100ms);
    double worst = 0; const auto began = std::chrono::steady_clock::now();
    while (since(began) < 200) { const auto ask = std::chrono::steady_clock::now(); const auto hz = rate.Hz(); worst = std::max(worst, since(ask)); require(hz == 240 || hz == 75, "A rate nobody read"); std::this_thread::sleep_for(1ms); }
    require(worst < 100, "Asking for the rate waited for its reading: " + std::to_string(worst) + " ms");
    hold = 0;
  }
  require(true, "The reader ended with its owner");
  // The real one answers, and is the composition's own.
  for (int i = 0; i < 200 && ScreenRate::Instance().Hz() < 0; ++i) std::this_thread::sleep_for(5ms);
  require(ScreenRate::Instance().Hz() == CompositionRefreshHz(), "The screen's rate differs from the composition's");
}
}  // namespace
int main() {
  try { parts(); screenRate(); }
  catch (const std::exception& error) { std::cout << "FAIL " << error.what() << " after " << checks << " checks\n"; return 1; }
  std::cout << "{\"passed\":true,\"checks\":" << checks << ",\"screenHz\":" << ScreenRate::Instance().Hz() << "}\n";
  return 0;
}
