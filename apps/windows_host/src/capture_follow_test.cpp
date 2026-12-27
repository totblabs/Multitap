// capture_follow.hpp: what the capture thread follows when an application
// changes the stream's own output mode (a game's exclusive fullscreen at
// another resolution, and back), what stays fatal, the settle/pacing rule, and
// the worker's notice when a capture still fails after its stream started.
// Pure: no display, capture, input, encoder or network is touched.
#include "capture_follow.hpp"
#include "capture_wgc_retry.hpp"
#include "media.hpp"
#include "stream_prepare_diagnostics.hpp"
#include "tile_motion.hpp"
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace host;
namespace {
unsigned checks = 0;
void require(bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); }
const std::wstring name = L"\\\\.\\DISPLAY3", identity = L"MONITOR\\TOTB0001|{4d36e96e}\\0003";
CaptureMonitor monitor(RECT bounds, const std::wstring& device = name, const std::wstring& id = identity) { return {device, id, bounds, true}; }

void followsTheOwnedOutput() {
  const auto selected = monitor({0, 0, 2560, 1440});
  const RECT game{0, 0, 1920, 1080};
  const auto followed = followedOwnedOutput(selected, {monitor(game)}, game);
  require(followed && sameRect(*followed, game), "The owned output at a game's resolution was not followed");
  const auto back = followedOwnedOutput(selected, {monitor({0, 0, 2560, 1440})}, RECT{0, 0, 2560, 1440});
  require(back && sameRect(*back, RECT{0, 0, 2560, 1440}), "The output back at its stream size was not followed");
  // Larger than the stream (a 1280x720 window, a 1920x1080 game) is followed too.
  const auto larger = followedOwnedOutput(monitor({0, 0, 1280, 720}), {monitor(game)}, game);
  require(larger && sameRect(*larger, game), "A larger mode was not followed");
  // A neighbour that does not overlap the output does not stop it.
  require(followedOwnedOutput(selected, {monitor(game), monitor({1920, 0, 3200, 1024}, L"\\\\.\\DISPLAY1", L"QEMU|0000")}, game).has_value(), "A non-overlapping display stopped the follow");
}

void refusesWhatIsNotTheSameOutput() {
  const auto selected = monitor({0, 0, 2560, 1440});
  const RECT game{0, 0, 1920, 1080};
  require(!followedOwnedOutput(selected, {monitor(game)}, std::nullopt), "Followed without a current display mode");
  require(!followedOwnedOutput(selected, {monitor(game)}, RECT{0, 0, 2560, 1440}), "Followed while the mode and the monitor disagree (between modes)");
  require(!followedOwnedOutput(selected, {monitor(game, name, L"OTHER|KEY")}, game), "Followed another device on the same GDI name");
  require(!followedOwnedOutput(selected, {monitor(game, L"\\\\.\\DISPLAY4")}, game), "Followed a monitor with another name");
  require(!followedOwnedOutput(selected, {}, game), "Followed a missing output");
  require(!followedOwnedOutput(selected, {monitor(game), monitor(game)}, game), "Followed an ambiguous output");
  require(!followedOwnedOutput(selected, {monitor(game), monitor({1000, 0, 2024, 768}, L"\\\\.\\DISPLAY1", L"QEMU|0000")}, game), "Followed an output another display overlaps");
  require(!followedOwnedOutput(monitor({0, 0, 2560, 1440}, name, L""), {monitor(game, name, L"")}, game), "Followed without a device identity");
}

void settlesBeforeFollowing() {
  using Clock = std::chrono::steady_clock;
  std::atomic<bool> stop{false};
  auto now = Clock::time_point{} + std::chrono::hours(1);
  const auto deadline = now + captureFollowSettle;
  unsigned waits = 0;
  const auto wait = [&](std::chrono::milliseconds step) { ++waits; now += step; };
  const auto clock = [&] { return now; };
  // Windows lands a mode change in steps: nothing, an intermediate size, then the final one twice.
  std::vector<std::optional<RECT>> seen{std::nullopt, RECT{0, 0, 2560, 1440}, RECT{0, 0, 1920, 1080}, RECT{0, 0, 1920, 1080}};
  size_t at = 0;
  const auto settled = settledOwnedOutput([&] { return seen[std::min(at++, seen.size() - 1)]; }, wait, clock, deadline, stop);
  require(settled && sameRect(*settled, RECT{0, 0, 1920, 1080}) && waits == 3, "The output was not followed once two observations agreed");
  // An output that keeps changing (or stays unreadable) gives up at the deadline, never later.
  now = Clock::time_point{} + std::chrono::hours(2); waits = 0; at = 0;
  const auto start = now;
  const auto flapping = settledOwnedOutput([&] { const LONG side = (at++ % 2) ? 1920 : 2560; return std::optional<RECT>(RECT{0, 0, side, 1080}); }, wait, clock, start + captureFollowSettle, stop);
  require(!flapping && now <= start + captureFollowSettle && waits == unsigned(captureFollowSettle / captureFollowStep),"A flapping output was followed or waited past the deadline");
  now = start; waits = 0;
  require(!settledOwnedOutput([] { return std::optional<RECT>(); }, wait, clock, start + captureFollowSettle, stop), "An unreadable output was followed");
  stop = true; waits = 0;
  require(!settledOwnedOutput([] { return std::optional<RECT>(RECT{0, 0, 1920, 1080}); }, wait, clock, start + captureFollowSettle, stop) && waits == 0, "A stopping stream kept waiting");
  require(captureFollowGap >= std::chrono::milliseconds(500) && captureFollowSettle < std::chrono::seconds(15), "Pacing must stay under the 15 s relay/client timeouts");
}

// Independent outputs settle together: Windows moves the second output in a
// later step than the first one's mode change.
void settlesEveryOutput() {
  using Clock = std::chrono::steady_clock;
  std::atomic<bool> stop{false};
  auto now = Clock::time_point{} + std::chrono::hours(1);
  unsigned waits = 0;
  const auto wait = [&](std::chrono::milliseconds step) { ++waits; now += step; };
  const RECT first{0, 0, 2560, 1440}, second{2560, 0, 4480, 1080}, game{0, 0, 1920, 1080}, moved{1920, 0, 3840, 1080};
  std::vector<std::optional<std::vector<RECT>>> seen{std::vector<RECT>{game, second}, std::vector<RECT>{game, moved}, std::vector<RECT>{game, moved}};
  size_t at = 0;
  const auto settled = settledOwnedOutputs([&] { return seen[std::min(at++, seen.size() - 1)]; }, wait, [&] { return now; }, now + captureFollowSettle, stop);
  require(settled && settled->size() == 2 && sameRect((*settled)[0], game) && sameRect((*settled)[1], moved) && waits == 2, "The outputs were followed before every one of them settled");
  at = 0; waits = 0; seen = {std::vector<RECT>{first, second}, std::nullopt, std::vector<RECT>{first, second}, std::vector<RECT>{first, second}};
  const auto unreadable = settledOwnedOutputs([&] { return seen[std::min(at++, seen.size() - 1)]; }, wait, [&] { return now; }, now + captureFollowSettle, stop);
  require(unreadable && waits == 3, "An output unreadable between two observations counted as settled");
}

// layout-keep-v1 (layout_keep.hpp): what tells Windows laying its displays out again from an application's own mode change.
constexpr auto inPlace = OwnedPlace::held, withBeside = OwnedPlace::beside, placeTaken = OwnedPlace::taken;
void tellsADisplacedOutput() {
  const std::wstring pcName = L"\\\\.\\DISPLAY1", pcIdentity = L"MONITOR\\REAL0001|{4d36e96e}\\0001", secondName = L"\\\\.\\DISPLAY4", secondIdentity = L"MONITOR\\TOTB0001|{4d36e96e}\\0004";
  const auto pc = [&](RECT bounds, bool primary) { return CaptureMonitor{pcName, pcIdentity, bounds, primary}; };
  const auto own = [&](RECT bounds, bool primary) { return CaptureMonitor{name, identity, bounds, primary}; };
  const std::vector<CaptureMonitor> one{own({0, 0, 1600, 900}, false)};  // what a command says: no primary flag
  require(ownedOutputsPlace(one, {own({0, 0, 1600, 900}, true)}) == inPlace, "An output in its place was taken for displaced");
  require(ownedOutputsPlace(one, {own({0, 0, 1280, 720}, true)}) == inPlace && ownedOutputsPlace(one, {own({0, 0, 1920, 1080}, true)}) == inPlace, "A game's own mode was taken for a displaced output");
  require(ownedOutputsPlace(one, {pc({0, 0, 1024, 768}, true)}) == placeTaken, "An output that Windows switched off stayed in its place");
  require(ownedOutputsPlace(one, {own({1024, 0, 2624, 900}, false), pc({0, 0, 1024, 768}, true)}) == placeTaken, "An output beside a display that came on stayed in its place");
  require(ownedOutputsPlace(one, {own({0, 0, 1600, 900}, true), pc({0, 0, 1024, 768}, false)}) == placeTaken, "A display over the output left it in its place");
  require(ownedOutputsPlace(one, {}) == placeTaken, "No monitor at all left the output in its place");
  require(ownedOutputsPlace(one, {{name, L"OTHER|KEY", {0, 0, 1600, 900}, true}}) == placeTaken, "Another device under the output's name was taken for it");
  // One that came on beside it takes nothing from the picture; windows can land on it, so it is told apart.
  require(ownedOutputsPlace(one, {own({0, 0, 1600, 900}, true), pc({1600, 0, 2624, 768}, false)}) == withBeside && ownedOutputsPlace(one, {pc({-1024, 0, 0, 768}, false), own({0, 0, 1600, 900}, true)}) == withBeside, "A display beside the output was not told, or displaced it");
  require(ownedOutputsPlace(one, {own({0, 0, 1280, 720}, true), pc({1600, 0, 2624, 768}, false)}) == withBeside, "A display beside a game's mode was not told");
  // One more output of the stream's own adapter is no display of the PC: a change of the number of outputs is under way.
  require(ownedOutputsPlace(one, {own({0, 0, 1600, 900}, true), {secondName, secondIdentity, {1600, 0, 2880, 720}, false}}) == inPlace, "Another output of the stream's own adapter was taken for a display of the PC");
  // Independent outputs: each has its own place; the one that is not at the origin need not be the primary.
  const std::vector<CaptureMonitor> two{own({0, 0, 1600, 900}, false), {secondName, secondIdentity, {1600, 0, 2880, 720}, false}};
  const CaptureMonitor second{secondName, secondIdentity, {1600, 0, 2880, 720}, false};
  require(ownedOutputsPlace(two, {own({0, 0, 1600, 900}, true), second}) == inPlace, "Two outputs in their places were displaced");
  require(ownedOutputsPlace(two, {own({0, 0, 800, 600}, true), {secondName, secondIdentity, {800, 0, 2080, 720}, false}}) == inPlace, "A game's mode moved the other output, which is no displaced layout");
  require(ownedOutputsPlace(two, {own({0, 0, 1600, 900}, true)}) == placeTaken, "One output of two that went off was not missed");
  // The person made the second one the main display in Windows' settings: theirs to choose, and both are captured where they are.
  require(ownedOutputsPlace(two, {own({-1600, 0, 0, 900}, false), {secondName, secondIdentity, {0, 0, 1280, 720}, true}}) == inPlace, "The main display that the person chose among the two was taken back");
  require(ownedOutputsPlace(two, {own({1024, 0, 2624, 900}, false), {secondName, secondIdentity, {2624, 0, 3904, 720}, false}, pc({0, 0, 1024, 768}, true)}) == placeTaken, "Two outputs beside a display that came on as the main one stayed in their place");
  require(ownedOutputsPlace(two, {own({0, 0, 1600, 900}, true), second, pc({2880, 0, 3904, 768}, false)}) == withBeside, "A display beside two outputs was not told");
}
// The capture may work again on the same output after these, and only these.
void saysWhenACaptureMayWorkAgain() {
  require(captureMayFollow("Windows capture failed (0x80070057)") && captureMayFollow("No initial virtual display frame"), "A capture that may work again ends its stream");
  // A driver reset took its device: what withCaptureDevice says (gpu_capture_test.cpp), journalled as a failure.
  require(captureMayFollow("Windows capture failed (0x887a0005)") && !streamObservationOk(captureDeviceLostStage, 0x887a0005u), "A capture whose device is gone ends its stream");
  require(streamObservationOk(displayArrivedStage, 1), "A monitor that was switched on during the stream reads as a failure of it");
  require(!captureMayFollow("Desktop capture failed; check the interactive desktop") && !captureMayFollow("") && !captureMayFollow("Capture frame compose failed"), "Another failure is followed");
}
// One wait for the outputs (LayoutKeep::Look): how often the layout is asked for, when it gives up, and what it writes down.
void asksForTheLayout() {
  using Clock = LayoutKeep::Clock;
  auto now = Clock::time_point{} + std::chrono::hours(1);
  std::vector<LayoutKept> answers; size_t at = 0; std::vector<uint32_t> records; unsigned asked = 0;
  const auto took = std::chrono::milliseconds(300);
  LayoutKeep keep([&](const std::function<bool()>&) { ++asked; now += took; return at < answers.size() ? answers[at++] : answers.back(); }, [&](uint32_t value) { records.push_back(value); }, [&] { return now; });
  // In its place: nothing is asked and nothing written.
  { LayoutKeep::Look look(keep, LayoutPlace::running, {}); require(!look.hold(inPlace) && !look.lost() && !look.asks() && look.asked() == Clock::duration::zero(), "An output in its place asked for the layout"); }
  require(!asked && records.empty(), "Nothing was displaced and something was written");
  // Displaced: asked, looked at again, and taken as it is once it is back. The time in it is not the output's.
  answers = {LayoutKept::failed, LayoutKept::again};
  { LayoutKeep::Look look(keep, LayoutPlace::start, {});
    require(look.hold(placeTaken) && look.hold(placeTaken) && !look.hold(inPlace) && look.lost() && look.asks() == 2 && !look.refused() && look.asked() == 2 * took, "The layout was not asked for until it was back"); now += std::chrono::milliseconds(100); }
  require(records.size() == 1 && records[0] == layoutKeepRecord(LayoutKept::again, LayoutPlace::start, 2, std::chrono::milliseconds(700)) && (records[0] & 0xf) == 2 && (records[0] >> 4 & 0xf) == 1 && (records[0] >> 8 & 0xff) == 2 && records[0] >> 16 == 700,
          "What was written does not say what happened");
  // Three failures in a row: the wait goes on as without a keeper. A refusal in between is none.
  answers = {LayoutKept::failed, LayoutKept::failed, LayoutKept::refused, LayoutKept::failed, LayoutKept::failed, LayoutKept::failed}; at = 0; asked = 0; records.clear();
  { LayoutKeep::Look look(keep, LayoutPlace::running, {});
    require(look.hold(placeTaken) && look.hold(placeTaken) && look.hold(placeTaken) && look.refused() && look.hold(placeTaken) && look.hold(placeTaken) && !look.hold(placeTaken) && !look.hold(placeTaken), "Three failures in a row did not end the asking"); }
  require(asked == 6 && records.size() == 1 && !layoutKeepRecordOk(records[0]), "A layout that did not come back was written as one that did");
  // No layout to keep (a session without one): as without a keeper, and nothing written.
  answers = {LayoutKept::none}; at = 0; records.clear();
  { LayoutKeep::Look look(keep, LayoutPlace::running, {}); require(!look.hold(placeTaken) && !look.lost() && !look.hold(placeTaken), "A keeper with nothing to keep held the wait"); }
  require(records.empty(), "A keeper with nothing to keep wrote something");
  // Something keeps changing the displays: at most twenty put-backs in a minute, over every wait of the stream.
  now += std::chrono::minutes(2); answers = {LayoutKept::again}; at = 0; asked = 0;
  for (unsigned n = 0; n < layoutKeepPerMinute; ++n) { LayoutKeep::Look look(keep, LayoutPlace::running, {}); require(look.hold(placeTaken), "A put-back within the minute's number was refused"); }
  { LayoutKeep::Look look(keep, LayoutPlace::running, {}); require(!look.hold(placeTaken) && asked == layoutKeepPerMinute, "The layout was fought over without an end"); }
  now += std::chrono::minutes(2);
  { LayoutKeep::Look look(keep, LayoutPlace::running, {}); require(look.hold(placeTaken), "A minute later the layout was not asked for"); }
  // A keeper that throws has failed; without one nothing is held, and the stop goes to the keeper.
  { LayoutKeep broken([](const std::function<bool()>&) -> LayoutKept { throw std::runtime_error("x"); }); LayoutKeep::Look look(broken, LayoutPlace::running, {}); require(look.hold(placeTaken) && look.hold(placeTaken) && !look.hold(placeTaken), "A keeper that throws was not counted as failed"); }
  { LayoutKeep none; LayoutKeep::Look look(none, LayoutPlace::running, {}); require(!look.hold(placeTaken) && !look.hold(withBeside) && !look.lost() && !none.keeps() && !none.alone(), "Without a keeper the wait was held"); }
  { bool stopped = false; LayoutKeep stops([&](const std::function<bool()>& stop) { stopped = stop(); return LayoutKept::failed; }); LayoutKeep::Look look(stops, LayoutPlace::running, [] { return true; }); (void)look.hold(placeTaken); require(stopped, "The keeper was not told that the stream stops"); }
  // Windows can hold one display change for 10 s: of the time in the keeper the outputs get back 4 s at most, or a stream that stands
  // still would be ended by the service (15 s without video) before the wait here gave up.
  answers = {LayoutKept::failed, LayoutKept::again}; at = 0; auto slow = std::chrono::milliseconds(3000);
  { LayoutKeep late([&](const std::function<bool()>&) { now += slow; return at < answers.size() ? answers[at++] : answers.back(); }, {}, [&] { return now; });
    LayoutKeep::Look look(late, LayoutPlace::running, {}); require(look.hold(placeTaken) && look.asked() == slow && look.hold(placeTaken) && look.asked() == layoutKeepAllowance, "Windows' own time was given back without an end"); }
}
// A display that came on beside the outputs (OwnedPlace::beside): switched off as well, with a short wait, and left on when it
// does not go off or keeps coming back. The picture goes on whatever comes of it.
void asksForADisplayBeside() {
  using Clock = LayoutKeep::Clock;
  auto now = Clock::time_point{} + std::chrono::hours(1); LayoutKept answer = LayoutKept::again; unsigned asked = 0; std::vector<uint32_t> records;
  auto took = std::chrono::milliseconds(200); bool stops = false;
  const auto make = [&] { return std::make_unique<LayoutKeep>([&](const std::function<bool()>& stop) { ++asked; now += took; stops = stop && stop(); return answer; }, [&](uint32_t value) { records.push_back(value); }, [&] { return now; }); };
  // It goes off: one put-back, looked at again, nothing lost and written as a display beside.
  { auto keep = make(); require(keep->alone(), "The outputs were not to be alone at first");
    { LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(look.hold(withBeside) && look.hold(withBeside) && !look.hold(inPlace) && asked == 1 && !stops && !look.lost() && !look.asks() && !look.refused() && look.asked() == took, "A display beside the outputs was not switched off once, or something was lost by it"); }
    require(records.size() == 1 && records[0] == layoutKeepRecord(LayoutKept::again, LayoutPlace::running, 1, took, true) && (records[0] >> 4 & 0xf) == (uint32_t(LayoutPlace::running) | 8) && layoutKeepRecordOk(records[0]) && keep->alone(), "What was written does not say that a display beside went off"); }
  // It stays in Windows' lists: three looks, then it is left on for ten minutes, for every wait and for the watch.
  asked = 0; records.clear();
  { auto keep = make();
    { LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(look.hold(withBeside) && look.hold(withBeside) && look.hold(withBeside) && look.hold(withBeside) && !look.hold(withBeside) && asked == 1, "A display that stays on was waited for without an end"); }
    require(records.size() == 1 && !layoutKeepRecordOk(records[0]) && !keep->alone(), "A display that stayed on was written as one that went off");
    { LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(!look.hold(withBeside) && asked == 1, "A display that stays on was asked for again at once"); }
    require(records.size() == 1, "A wait in which nothing was asked was written");
    now += layoutBesideRest; require(keep->alone(), "Ten minutes later the outputs were not to be alone");
    LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(look.hold(withBeside) && asked == 2, "Ten minutes later the display was not asked for"); }
  // Windows does not take it, or the desktop cannot be changed: left on at once. The keeper is told to stop after a second.
  for (const auto failed : {LayoutKept::failed, LayoutKept::refused, LayoutKept::none}) {
    answer = failed; took = std::chrono::milliseconds(1100); asked = 0; records.clear(); auto keep = make();
    { LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(!look.hold(withBeside) && !look.hold(withBeside) && asked == 1 && stops && !look.refused(), "A display that Windows keeps on held the wait, or its put-back had no end"); }
    require(!keep->alone() && records.size() == 1 && !layoutKeepRecordOk(records[0]), "A display that Windows keeps on was not left on, or not written");
  }
  // It keeps coming back (a monitor that wakes by itself): three times in ten minutes, then it is left on.
  answer = LayoutKept::again; took = std::chrono::milliseconds(200); asked = 0;
  { auto keep = make();
    for (size_t n = 0; n < layoutBesideTimes; ++n) { require(keep->alone(), "A display beside was left on too early"); LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(look.hold(withBeside) && !look.hold(inPlace), "A display that came back was not switched off"); now += std::chrono::seconds(20); }
    require(!keep->alone(), "A display that keeps coming back was fought over without an end");
    { LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(!look.hold(withBeside) && asked == layoutBesideTimes, "A display that keeps coming back was switched off once more"); }
    // One that takes the outputs' place is put away all the same.
    LayoutKeep::Look look(*keep, LayoutPlace::running, {}); require(look.hold(placeTaken) && look.lost(), "The outputs' own place was given up with a display beside"); }
  // It first lies beside and then takes the place: written as a put-back of the outputs, with what the last one said.
  records.clear(); answer = LayoutKept::right;
  { auto keep = make(); { LayoutKeep::Look look(*keep, LayoutPlace::resumed, {}); require(look.hold(withBeside), "A display beside was not asked for"); answer = LayoutKept::again; require(look.hold(placeTaken) && !look.hold(inPlace) && look.asks() == 1 && look.lost(), "The outputs' place was not asked for after a display beside"); }
    require(records.size() == 1 && (records[0] >> 4 & 0xf) == uint32_t(LayoutPlace::resumed) && (records[0] >> 8 & 0xff) == 1 && layoutKeepRecordOk(records[0]), "A wait with both was written as a display beside"); }
}
// A start whose outputs Windows laid out again (settleCaptureStart), in real time.
void settlesAStart() {
  std::atomic<bool> stop{false};
  CaptureSelection selected; selected.bounds = {0, 0, 1600, 900}; selected.monitors.push_back({name, identity, {0, 0, 1600, 900}, false});
  const std::vector<CaptureMonitor> right{monitor({0, 0, 1600, 900})}, away{monitor({0, 0, 1024, 768}, L"\\\\.\\DISPLAY1", L"MONITOR\\REAL0001|k")};
  std::vector<CaptureMonitor> shown = right; unsigned asked = 0; std::vector<uint32_t> records;
  const auto mode = [&]() -> std::optional<RECT> { for (const auto& value : shown) if (value.name == name) return value.bounds; return std::nullopt; };
  const auto observed = [&] { return shown; };
  LayoutKeep keep([&](const std::function<bool()>&) { ++asked; shown = right; return LayoutKept::again; }, [&](uint32_t value) { records.push_back(value); });
  { LayoutKeep::Look look(keep, LayoutPlace::start, {}); const auto found = settleCaptureStart(selected, observed, mode, look, stop); require(found && sameRect(*found, selected.bounds) && !asked, "A start in its place waited"); }
  shown = away;
  { LayoutKeep::Look look(keep, LayoutPlace::start, {}); const auto found = settleCaptureStart(selected, observed, mode, look, stop); require(found && sameRect(*found, selected.bounds) && asked == 1 && look.lost(), "A start whose layout Windows changed did not get it back"); }
  require(records.size() == 1 && layoutKeepRecordOk(records[0]), "The start's put-back was not written");
  // A display beside the output takes nothing from the picture: the start goes on at once (the checks after it report the display).
  shown = {right.front(), monitor({1600, 0, 2624, 768}, L"\\\\.\\DISPLAY1", L"MONITOR\\REAL0001|k")};
  { LayoutKeep::Look look(keep, LayoutPlace::start, {}); const auto found = settleCaptureStart(selected, observed, mode, look, stop); require(found && sameRect(*found, selected.bounds) && asked == 1, "A start waited for a display beside its output"); }
  // A game's mode as the start finds it: taken as it is, nothing put back.
  shown = {monitor({0, 0, 1280, 720})};
  { LayoutKeep::Look look(keep, LayoutPlace::start, {}); const auto found = settleCaptureStart(selected, observed, mode, look, stop); require(found && sameRect(*found, RECT{0, 0, 1280, 720}) && asked == 1, "A start over a game's mode did not take it"); }
  // Not back in time, without a keeper: what the first look found. A stop ends the wait with nothing.
  shown = away; LayoutKeep none; std::string said;
  { LayoutKeep::Look look(none, LayoutPlace::start, {}); try { (void)settleCaptureStart(selected, observed, mode, look, stop, std::chrono::milliseconds(250)); } catch (const std::exception& error) { said = error.what(); } }
  require(said == "Selected virtual monitor changed; reconnect the session", "A start that did not settle lost its reason");
  stop = true;
  { LayoutKeep::Look look(none, LayoutPlace::start, {}); require(!settleCaptureStart(selected, observed, mode, look, stop), "A stopped start went on"); }
}
// A change's wait for its proof (LayoutGone): over once two readings say that Windows has laid the displays out again.
void leavesAWaitWhenTheLayoutIsGone() {
  using Clock = LayoutGone::Clock;
  const auto began = Clock::time_point{} + std::chrono::hours(1); const auto ms = [](int value) { return std::chrono::milliseconds(value); };
  std::optional<bool> stands = false; unsigned read = 0;
  const auto reader = [&] { ++read; return stands; };
  { LayoutGone gone(reader, began); require(!gone(began + ms(150)) && !read, "A wait of the usual length was asked about"); require(!gone(began + ms(200)) && !gone(began + ms(230)) && read == 1 && !gone(began + ms(260)) && gone(began + ms(310)), "Two readings of a changed layout did not end the wait"); }
  { LayoutGone gone(reader, began); stands = false; (void)gone(began + ms(200)); stands = true; require(!gone(began + ms(260)), "A layout that stands ended the wait"); stands = false; require(!gone(began + ms(320)) && gone(began + ms(430)), "One reading between two steps of Windows counted with a later one"); }
  { stands = std::nullopt; LayoutGone gone(reader, began); for (int at = 200; at < 2500; at += 60) require(!gone(began + ms(at)), "A layout that cannot be read ended the wait"); }
}

void failureNoticeAfterTheStreamStarted() {
  const std::string fields = ",\"sessionId\":\"s-1\",\"epoch\":3,\"requestId\":\"r\",\"resizeId\":\"z\"";
  // Before its stream.info, a resize restart's failure is the resize's.
  require(captureFailureNotice(true, false, fields, "s-1", "capture_failed") == "{\"type\":\"stream.resize.failed\",\"reason\":\"resize_failed\"" + fields + "}", "A failing resize restart did not report the resize");
  // After it the service has completed the resize and would drop a resize
  // failure (the 15 s freeze): the stream itself is unavailable.
  require(captureFailureNotice(true, true, fields, "s-1", "capture_failed") == "{\"type\":\"stream.unavailable\",\"sessionId\":\"s-1\",\"reason\":\"capture_failed\"}", "A failure after the resized stream started was reported as a resize failure");
  require(captureFailureNotice(false, true, "", "s-2", "encoder_failed") == "{\"type\":\"stream.unavailable\",\"sessionId\":\"s-2\",\"reason\":\"encoder_failed\"}", "A plain stream's failure changed");
  require(captureFailureNotice(false, false, "", "s-3", "no_interactive_session") == "{\"type\":\"stream.unavailable\",\"sessionId\":\"s-3\",\"reason\":\"no_interactive_session\"}", "An early plain failure changed");
  // The followed WGC size change keeps its fixed diagnostic code.
  require(streamCaptureFailureCode(CaptureGeometryChanged().what()) == 2, "The geometry change lost its diagnostic code");
}
// The record of a follow that gave up (hostAction 200 stage 250): which of the topology cases it was.
void recordsWhatTheLastReadingShowed() {
  const auto selected = monitor({0, 0, 1920, 1080});
  const RECT mode{0, 0, 1920, 1080};
  // The owned output is there, with its identity, at its mode, alone: 1 monitor | name | identity | mode matches | mode read.
  require(captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor(mode)}, mode, true) == (1u | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7), "A clean reading");
  // Windows put the PC's own monitor back over it.
  const std::wstring pcName = L"\\\\.\\DISPLAY1", pcIdentity = L"MONITOR\\REAL0001|{4d36e96e}\\0001";
  const auto covered = captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor(mode), monitor({0, 0, 2560, 1440}, pcName, pcIdentity)}, mode, true);
  require((covered & 0xf) == 2 && (covered & (1u << 8)) && (covered & (1u << 5)), "Another monitor over the owned output");
  // The owned output went off: only the PC's monitor is left, and the mode of the old device cannot be read.
  const auto gone = captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor({0, 0, 2560, 1440}, pcName, pcIdentity)}, std::nullopt, true);
  require(gone == 1u, "The owned output gone");
  // The same output under another GDI name.
  const auto moved = captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor(mode, L"\\\\.\\DISPLAY4")}, std::nullopt, true);
  require(moved == (1u | 1u << 10), "The owned identity on another name");
  // Same name, another identity (the target was created again).
  const auto renewed = captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor(mode, name, L"MONITOR\\TOTB0002|{4d36e96e}\\0004")}, mode, true);
  require((renewed & (1u << 4)) && !(renewed & (1u << 5)), "A new identity under the same name");
  // The monitors could not be read; and a stream that cannot follow at all.
  require(captureTopologyObservation(selected, std::nullopt, mode, true) == (1u << 7 | 1u << 9), "An unreadable topology");
  require(captureTopologyObservation(selected, std::vector<CaptureMonitor>{monitor(mode)}, mode, false) & (1u << 11), "No follow possible");
  // The topology messages have codes of their own now (they all recorded 0).
  require(streamCaptureFailureCode("Selected virtual monitor changed; reconnect the session") == 14, "the changed-monitor code");
  require(streamCaptureFailureCode("A console or unselected monitor intersects the capture area") == 15, "the intersecting-monitor code");
  require(streamCaptureFailureCode("Cannot validate the selected virtual monitor topology") == 16, "the unreadable-topology code");
  require(streamCaptureFailureCode("Invalid owned virtual monitor geometry") == 20, "the last topology code");
  // What a stream start checks before its capture thread: codes of their own, the earlier ones unchanged.
  require(streamCaptureFailureCode("Validated virtual display geometry required") == 21 && streamCaptureFailureCode("Validated owned monitor selection is required") == 22, "the start's geometry codes");
  require(streamCaptureFailureCode("Invalid monitor coordinate") == 23 && streamCaptureFailureCode("Only the selected owned virtual monitors can be captured") == 24, "the start's selection codes");
  require(streamCaptureFailureCode("Invalid stream epoch") == 25 && streamCaptureFailureCode("encoder_format_unsupported") == 13 && streamCaptureFailureCode("anything else") == 0, "the start's command codes");
  require(!streamObservationOk(streamStartCheckStage, 14) && !streamObservationOk(workerLoopExceptionStage, 0), "A failed start was recorded as an observation");
  // The capture on GDI because WGC failed stays a failure; the tiles' rest for a moving picture is an observation
  // (the first build of 1.1.52 gave the rest the WGC failure's stage and journalled both ok).
  require(!streamObservationOk(wgcFailedStage, 0x80070057u) && !streamObservationOk(wgcFailedStage, 1), "A WGC failure was recorded as an observation");
  require(tileMotionRecordStage != wgcFailedStage && streamObservationOk(tileMotionRecordStage, 1u | (1u << 8)) && streamObservationOk(tileMotionRecordStage, 2u | (3u << 8)), "The tiles' rest was not an observation of its own");
}
}

int main() {
  const struct { const char* name; void (*run)(); } cases[] = {{"follows-owned-output", followsTheOwnedOutput}, {"refuses-other-output", refusesWhatIsNotTheSameOutput},
    {"settles-before-following", settlesBeforeFollowing}, {"settles-every-output", settlesEveryOutput}, {"failure-notice-after-start", failureNoticeAfterTheStreamStarted},
    {"records-last-reading", recordsWhatTheLastReadingShowed}, {"displaced-output", tellsADisplacedOutput}, {"capture-may-work-again", saysWhenACaptureMayWorkAgain}, {"asks-for-the-layout", asksForTheLayout}, {"asks-for-a-display-beside", asksForADisplayBeside},
    {"settles-a-start", settlesAStart}, {"leaves-a-wait", leavesAWaitWhenTheLayoutIsGone}};
  unsigned passed = 0, failed = 0;
  for (const auto& value : cases) try { value.run(); ++passed; } catch (const std::exception& error) { ++failed; std::cerr << value.name << ": " << error.what() << '\n'; }
  std::cout << "{\"kind\":\"capture-follow\",\"passed\":" << passed << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"displayChanged\":false,\"captureStarted\":false}\n";
  return failed ? 1 : 0;
}
