// still-repaint-v1 (still_repaint.hpp): the rule on a simulated clock in a model of the capture loop, fed with the
// field case (a program that draws its window 60 times a second without changing it, 20 ms of work a frame), and the
// real wait of the loop (FramePacer) ended by an input.
#include "frame_pacer.hpp"
#include "still_repaint.hpp"
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std::chrono_literals;
using host::StillRepaint;
using Clock = StillRepaint::Clock;
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }

struct Scene {
  double repaintHz = 60;                        // how often the desktop is drawn again (0: never)
  double workMs = 20;                           // the CPU work of a tick that took a new frame
  std::function<bool(double)> changes = [](double) { return false; };  // whether the drawing at this time (ms) changed the picture
  std::function<bool(double)> sends = [](double) { return false; };    // whether a tick at this time sends something else (a refinement)
  std::vector<double> inputs;                   // injected inputs (ms)
  double periodMs = 1000.0 / 60, seconds = 20;
  double stopsAt = 1e18;                        // the program draws for the last time before this (ms)
  bool holds = true;                            // the resting loop takes the frames out of the pool (Capture::holdFrames)
};
struct Run { double ticksPerSecond = 0, busyShare = 0, latestMs = 0, restShare = 0; std::vector<double> ticks, seenAt; };

// The loop of Agent::stream: a tick, its work, then the wait. Awake: a frame drawn since starts the next tick, no
// sooner than nine tenths of a period after the last; else the period's end does. Resting: only an input or the time.
// The capture's pool has two buffers: what is drawn while both are full comes once one is given back, in one frame.
Run play(const Scene& scene, bool rule = true) {
  Run run; StillRepaint still; const Clock::time_point zero{};
  const auto at = [&](double ms) { return zero + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(ms)); };
  const double gap = scene.repaintHz > 0 ? 1000 / scene.repaintHz : 1e18, end = scene.seconds * 1000;
  double now = 1000, drawn = 1000, busy = 0, rested = 0; size_t input = 0; std::vector<double> pending;
  // Frames in the pool, each with the changes it shows; `waiting` is what was drawn while there was no room.
  struct Frame { std::vector<double> changes; }; std::vector<Frame> pool; Frame waiting; bool late = false; std::vector<double> held; bool holding = false;
  const auto draw = [&](double until, bool takes) {
    for (; drawn <= until && drawn < scene.stopsAt; drawn += gap) {
      if (scene.changes(drawn)) waiting.changes.push_back(drawn);
      late = true;
      if (takes) { held.insert(held.end(), waiting.changes.begin(), waiting.changes.end()); holding = true; waiting = {}; late = false; }
      else if (pool.size() < 2) { pool.push_back(std::move(waiting)); waiting = {}; late = false; }
    }
  };
  const double began = now;
  while (now < began + end) {
    bool fresh = false, changed = false;
    draw(now, false);
    if (holding) { fresh = true; pending.insert(pending.end(), held.begin(), held.end()); held.clear(); holding = false; }
    for (auto& frame : pool) { fresh = true; pending.insert(pending.end(), frame.changes.begin(), frame.changes.end()); }
    pool.clear(); changed = !pending.empty();
    if (late) { pool.push_back(std::move(waiting)); waiting = {}; late = false; }
    const double work = fresh ? scene.workMs : 0.3, finish = now + work;
    run.ticks.push_back(now); busy += work;
    if (changed) { for (const double when : pending) run.latestMs = std::max(run.latestMs, now - when); pending.clear(); run.seenAt.push_back(now); }
    still.tick(at(now), fresh, changed || scene.sends(now), work);
    while (input < scene.inputs.size() && scene.inputs[input] <= finish) { still.wake(at(now)); ++input; }
    double next;
    if (rule && still.resting(at(now))) {
      next = std::chrono::duration<double, std::milli>(StillRepaint::until(at(now), at(finish)) - zero).count();
      if (input < scene.inputs.size() && scene.inputs[input] < next) next = std::max(finish, scene.inputs[input]);
      rested += next - now;
      if (scene.holds) {
        draw(finish, false);  // during the work nobody takes frames; after it every one at once
        for (auto& frame : pool) { held.insert(held.end(), frame.changes.begin(), frame.changes.end()); holding = true; }
        pool.clear(); if (late) { held.insert(held.end(), waiting.changes.begin(), waiting.changes.end()); holding = true; waiting = {}; late = false; }
        draw(next, true);
      }
    } else {
      draw(finish, false);
      next = pool.empty() && !holding ? std::max(finish, std::min(std::max(drawn < scene.stopsAt ? drawn : 1e18, now + scene.periodMs * 0.9), now + scene.periodMs)) : std::max(finish, now + scene.periodMs * 0.9);
    }
    now = next;
  }
  run.ticksPerSecond = double(run.ticks.size()) / scene.seconds; run.busyShare = busy / end; run.restShare = rested / end;
  return run;
}
// Whether the drawing at `ms` is the first at or after a multiple of `every`.
auto everyMs(double every, double hz = 60) { return [=](double ms) { return std::floor(ms / every) != std::floor((ms - 1000 / hz) / every); }; }

void field() {
  Scene scene;
  const auto before = play(scene, false), after = play(scene);
  require(before.ticksPerSecond > 45 && before.busyShare > 0.95, "The model does not show the field case: " + std::to_string(before.ticksPerSecond));
  require(after.ticksPerSecond < 16 && after.busyShare < 0.32, "A desktop drawn again without changing still takes " + std::to_string(after.ticksPerSecond) + " frames a second");
  std::cout << "{\"case\":\"field\",\"ticksBefore\":" << before.ticksPerSecond << ",\"ticksAfter\":" << after.ticksPerSecond << ",\"busyBefore\":" << before.busyShare << ",\"busyAfter\":" << after.busyShare << "}\n";
  // A loop that keeps up (6 ms a frame, drawn 30 times a second: every other tick finds no new frame) rests as well.
  Scene quick; quick.repaintHz = 30; quick.workMs = 6;
  require(play(quick).ticksPerSecond < 17, "Ticks without a new frame between the others kept the loop awake");
}
void caret() {
  // A caret blinking in a window that is drawn again all the time: rests between two blinks, and shows each in time.
  Scene scene; scene.changes = everyMs(530);
  const auto before = play(scene, false), after = play(scene);
  require(after.ticksPerSecond < before.ticksPerSecond * 0.8, "A blinking caret kept the loop awake");
  require(after.latestMs <= 70, "A blink was seen " + std::to_string(after.latestMs) + " ms late");
  std::cout << "{\"case\":\"caret\",\"ticksBefore\":" << before.ticksPerSecond << ",\"ticksAfter\":" << after.ticksPerSecond << ",\"latestMs\":" << after.latestMs << "}\n";
}
void animations() {
  for (const double every : {33.0, 66.0, 100.0, 200.0}) {
    Scene scene; scene.changes = everyMs(every);
    const auto before = play(scene, false), after = play(scene);
    require(after.ticks == before.ticks, "A picture that changes every " + std::to_string(int(every)) + " ms was read less often");
  }
}
void output() {
  // Nothing for three seconds, then a program prints for a second: the first line within a rest, the others as ever.
  Scene scene; scene.seconds = 6; const auto printing = [](double ms) { return ms >= 4000 && ms < 5000; }; scene.changes = printing;
  const auto run = play(scene);
  require(!run.seenAt.empty() && run.seenAt.front() - 4000 <= 70, "The first change after a rest came late");
  for (size_t n = 1; n < run.seenAt.size(); ++n) require(run.seenAt[n] - run.seenAt[n - 1] <= 25, "The output after the first line was read at the resting rate");
  require(run.restShare > 0.3, "The loop did not rest before the output");
}
void inputs() {
  // A key while the loop rests: a tick at once, and every frame for `quiet`, so what the key changes is seen as before.
  Scene scene; scene.seconds = 6; scene.inputs = {4003}; scene.changes = [](double ms) { return ms >= 4040 && ms < 4058; };
  const auto run = play(scene);
  double first = 0; for (const double tick : run.ticks) if (tick >= 4003) { first = tick; break; }
  require(first - 4003 <= 20.1, "An input did not wake the loop at once");
  require(run.latestMs <= 21, "What a key changed was seen " + std::to_string(run.latestMs) + " ms late");
  // Typing five keys a second, each shown 30 ms later, at twenty places within a tick: no key is shown later than a
  // tick, and on average as soon as without the rule.
  double without = 0, with = 0;
  for (int place = 0; place < 20; ++place) {
    Scene typing; typing.seconds = 10; for (double at = 2000; at < 10000; at += 200) typing.inputs.push_back(at + 7 + place);
    typing.changes = [place](double ms) { const double phase = std::fmod(ms - 37 - place, 200); return ms >= 2030 && ms < 10000 && phase >= 0 && phase < 1000.0 / 60; };
    const double before = play(typing, false).latestMs, after = play(typing).latestMs;
    require(before <= 21 && after <= 21, "A typed key was shown " + std::to_string(after) + " ms late, without the rule " + std::to_string(before));
    without += before / 20; with += after / 20;
  }
  require(with <= without + 2, "Typing was shown later than without the rule: " + std::to_string(with) + " ms, before " + std::to_string(without));
  std::cout << "{\"case\":\"typing\",\"latestMsBefore\":" << without << ",\"latestMsAfter\":" << with << "}\n";
}
void leftAlone() {
  Scene gpu; gpu.workMs = 3.5;
  require(play(gpu).ticks == play(gpu, false).ticks, "A desktop that reads a frame in 3.5 ms was read less often");
  Scene sharpening; sharpening.sends = [](double) { return true; };
  require(play(sharpening).ticks == play(sharpening, false).ticks, "A picture still being sharpened was read less often");
  // One unchanged frame a second for a minute, then a change: a still desktop never rests, its change is seen at once.
  Scene still; still.repaintHz = 1; still.seconds = 60;
  require(play(still).restShare == 0, "Single frames far apart were taken for a desktop that is drawn all the time");
}
void ends() {
  // The program stops drawing: the loop is awake again within a quarter of a second.
  StillRepaint rule; Clock::time_point now{}; now += 10s;
  for (int n = 0; n < 40; ++n, now += 20ms) rule.tick(now, true, false, 20);
  require(rule.resting(now), "The loop does not rest after 0.8 s");
  const auto stopped = now; for (; rule.resting(now) && now - stopped < 2s; now += 66ms) rule.tick(now, false, false, 0.3);
  require(now - stopped <= 265ms, "The loop went on resting after the repainting ended");
  for (int n = 0; n < 40; ++n, now += 20ms) rule.tick(now, true, false, 20);
  require(rule.resting(now), "A second repainting did not rest"); rule.wake(now);
  require(!rule.resting(now), "Waking did not end the rest");
  for (int n = 0; n < 12; ++n, now += 20ms) { rule.tick(now, true, false, 20); require(!rule.resting(now), "The rest came back sooner than a quarter of a second"); }
}
void lastChange() {
  // The program changes its picture a last time and stops drawing, at 200 places within a rest: seen within a rest
  // and the work of a tick. A loop that leaves the pool full reads old frames first and shows it later.
  double with = 0, without = 0;
  for (int place = 0; place < 200; ++place) {
    Scene scene; scene.seconds = 5; const double last = 4000 + place * 0.97; scene.stopsAt = last + 1000.0 / 60;
    scene.changes = [last](double ms) { return ms >= last && ms < last + 1000.0 / 60; };
    const auto kept = play(scene); require(kept.seenAt.size() == 1, "The last change before the desktop stood still was seen " + std::to_string(kept.seenAt.size()) + " times");
    require(kept.restShare > 0.3, "The loop did not rest before the last change");
    with = std::max(with, kept.latestMs); scene.holds = false; without = std::max(without, play(scene).latestMs);
  }
  require(with <= 70, "The last change was seen " + std::to_string(with) + " ms late");
  require(without > with + 30, "The model does not show what a full pool does: " + std::to_string(without));
  std::cout << "{\"case\":\"lastChange\",\"latestMsPoolLeftFull\":" << without << ",\"latestMs\":" << with << "}\n";
}
void slowTicks() {
  // A tick that takes longer than the rest itself (90 ms): the loop still leaves time to the other programs.
  Scene scene; scene.workMs = 90; const auto before = play(scene, false), after = play(scene);
  require(before.busyShare > 0.95 && after.busyShare < 0.76, "Ticks longer than the rest never rested: " + std::to_string(after.busyShare));
  // Nor does a still slower one fall out of its rest again and again: its own work is no pause of the program.
  for (const double work : {120.0, 170.0, 250.0}) {
    scene.workMs = work; const auto run = play(scene);
    require(run.restShare > 0.1 && run.busyShare < (work + 8) / (work + 33), "Ticks of " + std::to_string(work) + " ms hardly rested: busy " + std::to_string(run.busyShare));
  }
  std::cout << "{\"case\":\"slowTicks\",\"busyBefore\":" << before.busyShare << ",\"busyAfter\":" << after.busyShare << "}\n";
}
void realWait() {
  // The loop's wait while it rests: an injected input's event ends it at once, time alone after the whole rest.
  host::FramePacer pacer; const HANDLE input = CreateEventW(nullptr, FALSE, FALSE, nullptr); require(input != nullptr, "CreateEvent");
  const auto wait = [&] { const auto began = Clock::now(); const bool woken = pacer.wait(began + StillRepaint::rest, std::span<const HANDLE>(&input, 1), Clock::now()); return std::pair{woken, std::chrono::duration<double, std::milli>(Clock::now() - began).count()}; };
  const auto whole = wait(); require(!whole.first && whole.second >= 65, "The rest ended early: " + std::to_string(whole.second));
  SetEvent(input); const auto early = wait(); CloseHandle(input);
  require(early.first && early.second < 30, "An input did not end the rest: " + std::to_string(early.second));
}
}

int main() try {
  field(); caret(); animations(); output(); inputs(); leftAlone(); ends(); lastChange(); slowTicks(); realWait();
  std::cout << "{\"kind\":\"still-repaint\",\"passed\":10,\"checks\":" << checks << "}\n";
  return 0;
} catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
