// lock-stream-v1 with fakes for Windows: nothing is locked, captured or injected by these tests. The last part runs the
// worker's own lock loop with a real encoder and a real section, and a helper that is a function here.
#include "agent.hpp"
#include "lock_stream_entry.hpp"
#include "secure_desktop_service.hpp"
#include "stream_prepare_diagnostics.hpp"
#include "initial_viewport.hpp"
#include "sound_device_fixture.hpp"
#include <condition_variable>
#include <deque>
#include <iostream>

// Not without a name: names as short as these would hide in the headers that are compiled with them (C4459).
namespace lock_stream_test {
using namespace host;
using namespace host::lockstream;
int checks = 0;
void require(bool value, const char* why) { ++checks; if (!value) throw std::runtime_error(why); }
Json parse(const std::string& text) { return JsonParser::parse(text); }
const std::string me = "S-1-5-21-1-2-3-1001", other = "S-1-5-21-1-2-3-1002";

void marker() {
  const auto start = [](const char* more) { return parse(std::string(R"({"type":"session.start","sessionId":"s","mode":"stream")") + more + '}'); };
  require(requested(start(R"(,"lockStreamProtocol":"lock-stream-v1")")), "the Broker's marker");
  require(!requested(start("")) && !requested(start(R"(,"lockStreamProtocol":"lock-stream-v2")")) && !requested(start(R"(,"lockStreamProtocol":true)")), "no marker, no lock stream");
  require(!requested(start(R"(,"lockStreamProtocol":"lock-stream-v1","mediaProtocol":"tracks-v1")")), "independent outputs end at a lock as they did");
  require(!requested(parse(R"({"type":"session.start","mode":"console","lockStreamProtocol":"lock-stream-v1"})")), "and nothing but a stream");
  require(hasConsole(start(R"(,"lockStreamProtocol":"lock-stream-v1","hasConsole":true)")) && !hasConsole(start(R"(,"lockStreamProtocol":"lock-stream-v1")")) && !hasConsole(start(R"(,"hasConsole":"yes")")), "a VM's start says that it has a Console");
  require(workerMessage(workerEnter, "s") == R"({"type":"worker.lock.enter","sessionId":"s"})" && workerMessage(workerResult, "s", false) == R"({"type":"worker.lock.result","sessionId":"s","ok":false})", "the words between service and worker");
  require(clientMessage("s", Said::displayFailed) == R"({"type":"stream.lock","sessionId":"s","state":"display_failed"})", "three fields, as agreed");
  // The report: every name of the contract's table, whole JSON, small.
  const auto fields = parse('{' + reportField(reportCapabilities({true, true, true, ",\"streamProfileProtocol\":\"console-profile-v1\",\"maxStreamFps\":120", 2560, 1440, advertisedOwnedModes(2560, 1440)})).substr(1) + '}').get("lockStream");
  require(fields.get("protocol").string() == "lock-stream-v1" && fields.get("capabilities").get("interactiveSession").boolean() && fields.get("capabilities").get("streaming").boolean() && fields.get("capabilities").get("virtualDisplayReady").boolean(), "what the Broker asks for before it lays them over");
  const auto* monitors = std::get_if<Json::Array>(&fields.get("capabilities").get("monitors").value);
  require(monitors && monitors->size() == 1 && monitors->front().get("width").number() == 2560 && monitors->front().get("primary").boolean() && fields.get("capabilities").get("maxStreamFps").number() == 120, "one output with its size");
  require(reportField(reportCapabilities({false, false, false, "", 3840, 2160, advertisedOwnedModes(3840, 2160)})).size() < 1000, "and it stays small");
  require(parse('{' + reportRefusal("needs_sas").substr(1) + '}').get("lockStream").get("reason").string() == "needs_sas", "or why not");
}

// What the client hears, in order, never the same twice, and what the service holds back.
void words() {
  StreamLock lock;
  lock.begin(false, 0);
  require(lock.locked(5).said == Said::none && !lock.held() && lock.unlocked(6).said == Said::none && lock.video(7).said == Said::none, "an unmarked stream hears nothing and nothing is held back");
  lock.begin(true, 100);
  require(lock.unlocked(110).said == Said::none && !lock.held(), "an unlock nobody heard a lock for");
  auto step = lock.locked(400);
  require(step.said == Said::locked && step.ms == 300 && lock.held() && lock.last() == Said::locked, "locked");
  require(lock.locked(410).said == Said::none && lock.held(), "once: Windows and the worker both say it");
  lock.returned(true); require(!lock.returning() && lock.video(420).said == Said::none && lock.held(), "an answer without a request is none");
  step = lock.unlocked(1400); require(step.said == Said::unlocked && step.ms == 1000 && lock.held(), "unlocked: the desktop is not there yet");
  lock.leaving(); require(lock.video(1410).said == Said::none, "a picture of the lock screen still on its way");
  lock.returned(true); step = lock.video(1650);
  require(step.said == Said::ready && step.ms == 250 && !lock.held() && lock.video(1700).said == Said::none, "ready with the first picture of the desktop, once");
  // Locked again in the middle of each step.
  (void)lock.locked(2000); (void)lock.unlocked(2100); lock.leaving();
  step = lock.locked(2150); lock.returned(true);
  require(step.said == Said::locked && !lock.returning() && lock.video(2200).said == Said::none && lock.held(), "a lock overtakes the answer of the leave before it");
  (void)lock.unlocked(2300); lock.leaving(); lock.returned(true); step = lock.locked(2310);
  require(step.said == Said::locked && lock.video(2320).said == Said::none && lock.held(), "and the picture that was to come");
  // The desktop did not come back yet: not one word to the client, until it does, without its size this time.
  (void)lock.unlocked(2400); lock.leaving(); lock.returned(true); lock.again();
  require(lock.video(2410).said == Said::none && lock.held() && lock.last() == Said::unlocked, "another try of the capture");
  lock.leaving(); lock.returned(false); require(lock.video(2500).said == Said::displayFailed && !lock.held(), "the desktop, but not at the size asked for");
  // That display is tried once more: unlocked again, with the input held back, and either word after it.
  step = lock.retried(2600); require(step.said == Said::unlocked && step.ms == 100 && lock.held() && lock.retried(2610).said == Said::none, "another try of its display, once");
  lock.leaving(); lock.returned(false); require(lock.video(2700).said == Said::displayFailed && !lock.held(), "told again where it failed again");
  (void)lock.retried(2800); lock.leaving(); lock.returned(true); require(lock.video(2900).said == Said::ready && lock.retried(2950).said == Said::none && !lock.held(), "and ready where it worked: nothing to try any more");
  (void)lock.locked(2960); (void)lock.unlocked(2970); lock.leaving(); lock.returned(false); (void)lock.video(2975); (void)lock.retried(2980); lock.leaving();
  step = lock.locked(2985); lock.returned(false); require(step.said == Said::locked && lock.video(2990).said == Said::none && lock.held() && lock.retried(2995).said == Said::none, "a lock during that try");
  lock.begin(true, 3000); require(lock.last() == Said::none && !lock.held(), "the next stream begins anew");
}

void sessions() {
  const ConsoleNow locked{3, true, true, true, me}, open{3, true, true, false, me};
  using C = std::vector<SessionChange>;
  require(goesOn(3, me, locked, {{sessionLock, 3}}) && lockedAfter(3, locked, {{sessionLock, 3}}), "its own lock");
  require(goesOn(3, me, open, {{sessionUnlock, 3}}) && !lockedAfter(3, open, {{sessionUnlock, 3}}), "its own unlock");
  // The notification and Windows' answer flip at different moments: the last notification says it.
  require(lockedAfter(3, open, {{sessionLock, 3}}) && !lockedAfter(3, locked, {{sessionUnlock, 3}}) && lockedAfter(3, locked, C{}) && !lockedAfter(3, open, C{}), "flag and notification apart");
  require(lockedAfter(3, open, {{sessionLock, 3}, {sessionUnlock, 3}, {sessionLock, 3}}) && !lockedAfter(3, locked, {{sessionLock, 3}, {sessionUnlock, 3}}), "lock and unlock in one go");
  require(goesOn(3, me, locked, {{5, 7}, {sessionLock, 3}}) && goesOn(3, me, open, C{}), "another session's sign-in is not this one's");
  // Everything else ends the stream as ever.
  require(!goesOn(3, me, {4, true, true, true, other}, {{1, 4}, {2, 3}}), "a user switch while locked: the console is another session's");
  require(!goesOn(3, me, {3, true, true, true, other}, {{sessionLock, 3}}), "another account in the same session");
  require(!goesOn(3, me, {3, true, false, false, ""}, {{6, 3}}), "a sign-out while locked");
  require(!goesOn(3, me, locked, {{6, 3}}) && !goesOn(3, me, locked, {{sessionLock, 3}, {2, 3}}) && !goesOn(3, me, locked, {{9, 3}}) && !goesOn(3, me, locked, {{sessionLock, 0xffffffffu}}), "a sign-out, a disconnect, another control, and what says no session");
  require(!goesOn(3, me, {3, false, true, true, me}, {{sessionLock, 3}}), "the console went to RDP");
  require(!goesOn(3, me, {3, true, false, true, me}, {{sessionLock, 3}}) && !goesOn(3, "", locked, {{sessionLock, 3}}) && !goesOn(0, me, {0, true, true, true, me}, C{}), "nothing that cannot be read");
  // A lock screen that asks for Ctrl+Alt+Del cannot be opened from afar: the lock ends the stream. Asked only then.
  int asked = 0; const auto sas = [&asked](bool needed) { return [&asked, needed] { ++asked; return needed; }; };
  require(after(3, me, locked, {{sessionLock, 3}}, sas(false)) == true && asked == 1 && !after(3, me, locked, {{sessionLock, 3}}, sas(true)) && !after(3, me, locked, C{}, sas(true)) && asked == 3, "a lock that can be opened, and one that cannot");
  require(after(3, me, open, {{sessionUnlock, 3}}, sas(true)) == false && after(3, me, open, C{}, sas(true)) == false && !after(3, me, locked, {{6, 3}}, sas(false)) && asked == 3, "an open Windows is not asked, and every other end stays one");
}

void shapes() {
  const Fit wide = fit(1920, 1080, 1600, 1200), tall = fit(1920, 1080, 2560, 1080), same = fit(1280, 800, 2560, 1600);
  require(wide.x == 0 && wide.width == 1600 && wide.height == 900 && wide.y == 150, "bars above and below, not stretched");
  require(tall.y == 0 && tall.height == 1080 && tall.width == 1920 && tall.x == 320, "bars beside it");
  require(same.x == 0 && same.y == 0 && same.width == 2560 && same.height == 1600 && fit(0, 5, 5, 5).width == 0, "the same shape fills it");
  const auto move = [](double x, double y) { return parse("{\"type\":\"input\",\"event\":\"move\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + "}"); };
  const auto middle = onDisplay(move(0.5, 0.5), wide, 1600, 1200), edge = onDisplay(move(0.25, 0.05), wide, 1600, 1200);
  require(std::abs(middle.get("x").number() - 0.5) < 0.001 && std::abs(middle.get("y").number() - 0.5) < 0.001, "the middle stays the middle");
  require(std::abs(edge.get("x").number() - 0.25) < 0.001 && edge.get("y").number() == 0, "on a bar: the nearest edge");
  const auto key = onDisplay(parse(R"({"type":"input","event":"key","vk":65,"down":true})"), wide, 1600, 1200);
  require(key.get("vk").number() == 65 && std::holds_alternative<std::nullptr_t>(key.get("x").value), "a key has no place");
}
// The desktop as it is: a place in the picture, bars and all, is the same place in the area around the display.
void around() {
  const auto at = [](double value, int from, int to) { return from + value * (to - from - 1); };
  for (const auto& [display, width, height] : std::vector<std::tuple<Area, int, int>>{{{0, 0, 1920, 1080}, 1600, 1200}, {{0, 0, 1920, 1080}, 2560, 1080}, {{1920, -200, 1920 + 1080, 1720}, 1280, 720}, {{0, 0, 3840, 2160}, 640, 400}}) {
    const Area area = lockstream::around(display, width, height);
    const Fit in = fit(display.right - display.left, display.bottom - display.top, width, height);
    for (const double place : {0.0, 0.25, 0.5, 0.75, 1.0}) {
      // That place of the display, where it lies in the picture, comes back to it.
      const double x = (in.x + place * (in.width - 1)) / (width - 1), y = (in.y + place * (in.height - 1)) / (height - 1);
      const double step = std::max(double(display.right - display.left) / in.width, 1.0);
      require(std::abs(at(x, area.left, area.right) - at(place, display.left, display.right)) <= step && std::abs(at(y, area.top, area.bottom) - at(place, display.top, display.bottom)) <= step, "a place in the picture is that place on the display");
    }
  }
  require(lockstream::around({0, 0, 1600, 900}, 1600, 900) == Area{0, 0, 1600, 900} && lockstream::around({0, 0, 1600, 900}, 1, 1) == Area{0, 0, 1600, 900}, "the same shape is the display itself");
}
// A stream that was opened while Windows was locked, and its display.
void displays() {
  using State = LockedDisplay::State; using Answer = LockedDisplay::Answer;
  uint64_t waited = 0;
  {
    LockedDisplay one; one.begin(false);
    require(one.state() == State::none && !one.ready(true, true, 5, waited) && one.leave() == std::optional<bool>(false) && one.answered(true, false, 6) == Answer::other && !one.retry(999999) && one.lockedAgain() == State::none, "every other stream: nothing to prepare, and the leave is an ordinary one");
  }
  {
    LockedDisplay one; one.begin(true);
    require(one.state() == State::waits && !one.leave() && one.lockedAgain() == State::none, "it waits, and nothing is told to the worker");
    require(!one.ready(true, false, 1000, waited) && waited == 0 && !one.ready(false, true, 1700, waited) && waited == 700 && one.state() == State::waits, "not before this service has done its part, and not while something else is at work");
    require(one.ready(true, true, 2400, waited) && waited == 1400 && one.state() == State::preparing && !one.ready(true, true, 2500, waited), "then, once");
    require(one.leave() == std::optional<bool>(true) && one.told() && !one.leave(), "told once");
    require(one.answered(true, false, 4000) == Answer::done && one.state() == State::none && !one.told() && one.leave() == std::optional<bool>(false) && !one.retry(999999), "it has its display, and the next lock is an ordinary one");
  }
  {
    LockedDisplay one; one.begin(true); (void)one.ready(true, false, 1, waited);
    require(!one.ready(true, false, LockedDisplay::waitMs, waited) && one.ready(true, false, LockedDisplay::waitMs + 1, waited), "with what there is after that long");
    // Locked again before the worker was told, while it prepares, and after it could not.
    require(one.lockedAgain() == State::preparing && one.state() == State::waits && !one.leave(), "locked again before the worker was told: the next unlock");
    require(one.ready(true, true, 90000, waited) && waited == 0 && one.leave() == std::optional<bool>(true), "counted anew");
    require(one.lockedAgain() == State::none && one.told(), "what it was told goes on, and it says what came of it");
    require(one.answered(false, true, 91000) == Answer::again && one.state() == State::waits && !one.told(), "it was locked before that was done");
    (void)one.ready(true, true, 1, waited); (void)one.leave();
    require(one.answered(false, false, 100000) == Answer::done && one.state() == State::asItIs && !one.leave(), "Windows did not give the display: as it is");
    // A size that is asked for tries it again, not the one that the client asks for with the word of the failure.
    require(!one.retry(100050) && !one.retry(100000 + LockedDisplay::retryMs - 1) && one.state() == State::asItIs, "not at once");
    require(one.retry(100000 + LockedDisplay::retryMs) && one.state() == State::preparing && !one.retry(200000) && one.leave() == std::optional<bool>(true) && !one.retry(200000), "a size asked for later, once");
    require(one.answered(false, false, 200000) == Answer::done && one.state() == State::asItIs && !one.retry(200050) && one.retry(300000) && one.leave() == std::optional<bool>(true) && one.answered(true, false, 300500) == Answer::done && one.state() == State::none, "and again, until it has its display");
    one.begin(true); (void)one.ready(true, true, 1, waited); (void)one.leave(); (void)one.answered(false, false, 2); (void)one.retry(50000);
    require(one.lockedAgain() == State::preparing && one.state() == State::waits && !one.leave(), "locked again before the worker was told of that try");
    (void)one.ready(true, true, 60000, waited); (void)one.leave(); (void)one.answered(false, false, 60001);
    require(one.lockedAgain() == State::asItIs && one.state() == State::waits && one.ready(true, true, 5, waited), "and so does the next unlock");
  }
  {
    // Locked and opened again while the worker prepares it, and Windows does not give the display: the worker is about to be told to show the
    // lock screen, over an open Windows, and says from there that the desktop is back. It waits for that, and is prepared anew.
    LockedDisplay one; one.begin(true); (void)one.ready(true, true, 1, waited); (void)one.leave();
    require(one.lockedAgain() == State::none && one.answered(false, false, 500) == Answer::again && one.state() == State::waits, "a lock that is over already counts where the display is missing");
    require(one.ready(true, true, 600, waited) && waited == 0 && one.leave() == std::optional<bool>(true) && one.answered(false, false, 700) == Answer::done && one.state() == State::asItIs, "prepared anew, and that lock counts once");
    (void)one.retry(50000); (void)one.leave(); (void)one.lockedAgain();
    require(one.answered(false, false, 51000) == Answer::again && one.state() == State::waits, "so it does during another try");
    (void)one.ready(true, true, 52000, waited); (void)one.leave(); (void)one.lockedAgain();
    require(one.answered(true, false, 53000) == Answer::done && one.state() == State::none && one.leave() == std::optional<bool>(false), "with its display there is nothing to prepare after it");
  }
  require(parse(workerMessage(workerLeave, "s", std::nullopt, 12345)).get("workerDeadlineMs").number() == 12345 && workerMessage(workerLeave, "s") == R"({"type":"worker.lock.leave","sessionId":"s"})", "until when, only where there is something to prepare");
}
void sas() {
  require(!asksForSas(std::nullopt, std::nullopt, false) && asksForSas(std::nullopt, std::nullopt, true), "Windows 10 and 11 do not ask, a server does");
  require(asksForSas(0u, 1u, false) && !asksForSas(1u, 0u, true) && asksForSas(std::nullopt, 0u, false) && !asksForSas(std::nullopt, 1u, false), "the policy first, then the account's own setting");
}

std::string said(const std::vector<Json>& events) {
  std::string all;
  for (const auto& e : events) { const auto kind = e.get("event").string(); all += kind == "button" ? (e.get("down").boolean() ? "D" : "U") : kind == "move" ? "m" : "?"; }
  return all;
}
Json touchOf(const char* contacts) { return parse(std::string(R"({"type":"input","event":"touch","contacts":[)") + contacts + "]}"); }
void fingers() {
  TouchAsMouse touch;
  const auto down = touch.events(touchOf(R"({"id":1,"phase":"down","x":0.5,"y":0.25})"));
  require(said(down) == "mD" && down[1].get("button").string() == "left" && down[1].get("x").number() == 0.5 && down[1].get("y").number() == 0.25, "a finger is the left button where it touches");
  require(said(touch.events(touchOf(R"({"id":1,"phase":"move","x":0.5,"y":0.5},{"id":2,"phase":"down","x":0.1,"y":0.1})"))) == "m", "a second finger says nothing");
  require(said(touch.events(touchOf(R"({"id":1,"phase":"up","x":0.5,"y":0.5})"))) == "U" && said(touch.events(touchOf(R"({"id":2,"phase":"up","x":0.1,"y":0.1})"))).empty(), "lifted");
  (void)touch.events(touchOf(R"({"id":3,"phase":"down","x":0.5,"y":0.5})"));
  const auto gone = touch.events(touchOf(R"({"id":3,"phase":"cancel","x":0.5,"y":0.5})"));
  require(said(gone) == "mU" && gone[1].get("x").number() == 0, "one that is given up presses nothing where it was");
}

// The helper, with a Windows of its own.
struct World {
  HelperConfig config{3, me, 64, 32};
  Seen seen{3, Session::locked, me, true, true, true, true, 3, false};
  uint64_t now = 1000;
  std::deque<Json> incoming; std::vector<std::string> injected; std::vector<uint32_t> notes;
  std::vector<unsigned> lifts; std::vector<uint8_t> screen = std::vector<uint8_t>(64 * 32 * 4, 7);
  Lifted lifted{Front::lockApp, false, true}; int captures = 0, frames = 0, released = 0, ticks = 0, most = 20000; bool isStopped = false, hasPicture = true, takes = true;
  secure::ipc::InputCounts counts;
  std::function<void(World&)> each;
  HelperIo io() {
    HelperIo i;
    i.look = [this] { return seen; };
    i.nowMs = [this] { return now; };
    i.lift = [this](unsigned before) { lifts.push_back(before); return lifted; };
    i.capture = [this](std::vector<uint8_t>& p) { ++captures; if (!hasPicture) return false; p = screen; return true; };
    i.frame = [this](const std::vector<uint8_t>&) { ++frames; return takes; };
    i.alive = [this](uint32_t note) { if (notes.empty() || notes.back() != note) notes.push_back(note); };
    i.nextInput = [this]() -> std::optional<Json> { if (incoming.empty()) return {}; auto e = incoming.front(); incoming.pop_front(); return e; };
    i.inject = [this](const Json& e) { injected.push_back(e.get("event").string()); return true; };
    i.release = [this] { ++released; };
    i.stopped = [this] { return isStopped; };
    i.note = [this](secure::InputNote what) { using N = secure::InputNote; ++(what == N::received ? counts.received : what == N::dropped ? counts.dropped : what == N::injected ? counts.injected : counts.refused); };
    i.wait = [this](uint32_t ms) { now += ms; if (++ticks > most) throw std::runtime_error("the helper did not end"); if (each) each(*this); };
    return i;
  }
  HelperExit run() { return runHelper(config, io()); }
  void state(Session to, bool winlogon) { seen.state = to; seen.inputWinlogon = winlogon; seen.inputDefault = !winlogon; }
};
const Json key = parse(R"({"type":"input","event":"key","vk":65,"down":true})"), click = parse(R"({"type":"input","event":"button","button":"left","down":true,"x":0.5,"y":0.5})"),
           relative = parse(R"({"type":"input","event":"moveRelative","dx":5,"dy":5})"), reset = parse(R"({"type":"input.reset"})"), tap = touchOf(R"({"id":1,"phase":"down","x":0.5,"y":0.25})");

// Windows' clock over a desktop that is not locked.
void clocks() {
  struct Desk {
    std::function<Front(const Desk&)> front; uint64_t now = 0; std::vector<uint64_t> keys; unsigned wakes = 0; bool dark = false; std::function<bool(const Desk&)> over = [](const Desk&) { return false; };
    ClockTaken run() { return takeClockAway({[this] { return front(*this); }, [this] { return dark; }, [this] { ++wakes; }, [this] { keys.push_back(now); }, [this] { return over(*this); }, [this] { return now; }, [this](uint32_t ms) { now += ms; }}); }
  };
  // As it was measured (run 53071648631): the clock is in front for 519 ms more, then the lock's own hidden window, and after 895 ms the user's.
  const auto goes = [](uint64_t since) { return since < 519 ? Front::lockApp : since < 895 ? Front::lockShell : Front::other; };
  for (const Front front : {Front::other, Front::nothing}) { Desk d{[=](const Desk&) { return front; }}; const auto v = d.run(); require(!v.there && v.gone && !v.keys && d.keys.empty() && !d.wakes && d.now == 0, "no clock: no key for a program of the user's, the mouse is not moved, and no time lost"); require(!v.lit, "nothing was turned on");
    d.dark = true; const auto w = d.run(); require(w.lit && !w.there && w.gone && !w.keys && d.keys.empty() && d.wakes == 1 && d.now == (front == Front::other ? 0 : litMs), "the display is off: turned on with a movement of the mouse, and still no key"); }
  // The lock app slept as the display went off (run 53083240563): nothing in front in the dark, and the clock 35 ms after the display is on.
  { Desk d{[&](const Desk& x) { return !x.wakes || x.now < 35 ? Front::nothing : x.keys.empty() ? Front::lockApp : goes(x.now - x.keys[0]); }}; d.dark = true; const auto v = d.run();
    require(v.lit && v.there && v.gone && v.keys == 1 && d.wakes == 1 && d.keys[0] >= 35 && d.keys[0] < 60, "the clock that the display brings is taken away too"); }
  { Desk d{[](const Desk& x) { return x.now < 200 ? Front::nothing : Front::other; }}; d.dark = true; const auto v = d.run(); require(v.lit && !v.there && !v.keys && d.now >= 200 && d.now < 240, "no clock comes: no longer than until the user's window is there"); }
  { Desk d{[](const Desk&) { return Front::nothing; }}; d.dark = true; d.over = [](const Desk& x) { return x.now > 100; }; (void)d.run(); require(d.now < 200, "nor past the end of the stream"); }
  { Desk d{[&](const Desk& x) { return x.keys.empty() ? Front::lockApp : goes(x.now - x.keys[0]); }}; const auto v = d.run(); require(v.there && v.gone && v.keys == 1 && d.keys == std::vector<uint64_t>{0} && d.now >= 895 && d.now < 940, "one key, and the desktop is waited for"); }
  { Desk d{[&](const Desk& x) { return x.keys.size() < 2 ? Front::lockApp : goes(x.now - x.keys[1]); }}; const auto v = d.run(); require(v.gone && v.keys == 2 && d.keys == std::vector<uint64_t>({0, clockMs}), "the first key only woke the display: a second one"); }
  { Desk d{[](const Desk&) { return Front::lockShell; }}; const auto v = d.run(); require(v.there && !v.gone && !v.keys && d.now == clockLimitMs, "the lock's own hidden window is waited out, and not for ever"); }
  { Desk d{[](const Desk&) { return Front::lockApp; }}; const auto v = d.run(); require(v.there && !v.gone && v.keys == 4 && d.now == clockLimitMs, "a clock that stays does not hold the stream up for long"); }
  { Desk d{[](const Desk&) { return Front::lockApp; }}; d.over = [](const Desk& x) { return x.now > 100; }; require(d.run().keys == 1 && d.now < 200, "Windows is locked, or the stream ends: nothing more"); }
  { Desk d{[](const Desk&) { return Front::lockApp; }}; d.over = [](const Desk&) { return true; }; (void)d.run(); require(!d.wakes && d.keys.empty(), "over before it began"); }
  require(!workerRow(record(Record::clock, 5 | 256)).ok && workerRow(record(Record::clock, 2)).ok && workerRow(record(Record::clock, 2)).value == 2 && !workerRow(record(Record::clock, 2)).time, "its record");
}
// What Windows draws while the display is off.
void dark() {
  std::vector<uint8_t> picture(64 * 32 * 4); require(blank(picture.data(), 64 * 32), "black all over");
  for (size_t i = 3; i < picture.size(); i += 4) picture[i] = 255;
  require(blank(picture.data(), 64 * 32), "whatever the fourth byte says"); picture[picture.size() - 2] = 1; require(!blank(picture.data(), 64 * 32), "one faint point is a picture");
}
void scopes() {
  World w; const auto of = [&] { return scopeOf(w.config, w.seen); };
  require(of() == Scope::lockScreen, "the lock screen of the stream's own locked session");
  w.state(Session::locked, false); require(of() == Scope::covered, "the user's desktop has the input of a locked session: Windows' lock app, or nothing yet");
  w.state(Session::unlocked, true); require(of() == Scope::leaving, "unlocked, and the lock screen still shows");
  w.state(Session::unlocked, false); require(of() == Scope::opened, "the desktop is back");
  w.state(Session::locked, true); w.seen.threadWinlogon = false; require(of() == Scope::wait, "not on that desktop yet");
  w = World{}; w.seen.state = Session::unknown; require(of() == Scope::wait, "what Windows does not say is nothing sure");
  w = World{}; w.seen.session = 0; require(of() == Scope::wait, "no answer about the console");
  for (int i = 0; i < 5; ++i) {
    w = World{};
    if (i == 0) w.seen.sid = other; else if (i == 1) w.seen.state = Session::nobody; else if (i == 2) w.seen.system = false; else if (i == 3) w.seen.winSta0 = false; else w.seen.ownSession = 4;
    require(of() == Scope::lost, "another person, nobody, or not this process's place");
  }
}
void helper() {
  { World w; w.each = [](World& x) { if (x.ticks == 5) { x.incoming = {key, click, relative, tap, reset}; } if (x.ticks == 400) x.isStopped = true; };
    require(w.run() == HelperExit::transportClosed && w.frames == 1 && w.captures > 10, "a still lock screen is one picture, however often it is looked at");
    require(w.injected == std::vector<std::string>({"key", "button", "move", "button"}) && w.counts.received == 5 && w.counts.dropped == 1 && w.counts.injected == 4, "keys, clicks and a tap reach it; a movement without a place does not");
    require(w.released == 2 && w.lifts.empty() && sightOf(w.notes.back()) == Sight::lockScreen, "released when told, and at the end"); }
  // Windows' lock app lies over it: no picture of the user's desktop, no input to it, and a key brings the lock screen out.
  { World w; w.state(Session::locked, false);
    w.each = [](World& x) { if (x.ticks == 3) x.incoming = {key, click}; if (x.lifts.size() == 2 && x.captures == 0) x.state(Session::locked, true); if (x.ticks == 300) x.state(Session::unlocked, true); if (x.ticks == 320) x.state(Session::unlocked, false); };
    require(w.run() == HelperExit::opened, "the whole way to the desktop");
    require(w.lifts == std::vector<unsigned>({0, 1}) && w.injected.empty() && w.counts.dropped == 2 && w.frames == 1, "two keys, and nothing of the client's");
    bool app = false, leaving = false; for (const uint32_t n : w.notes) { app |= sightOf(n) == Sight::lockApp; leaving |= sightOf(n) == Sight::leaving; }
    require(app && leaving && (stepsOf(w.notes.back()) & 255) == 2, "it says what it saw and what it did"); }
  // What a step can do is the other side's; the loop only counts it, and goes on for as long as it takes.
  { World w; w.state(Session::locked, false); w.lifted = {Front::other, true, false}; w.each = [](World& x) { if (x.now > 30000) x.isStopped = true; };
    require(w.run() == HelperExit::transportClosed && w.captures == 0 && w.lifts.size() > 10 && w.lifts.size() < 20, "tried again and again, less often after the first ten");
    require(sightOf(w.notes.back()) == Sight::desktop && stepsOf(w.notes.back()) == w.lifts.size() << 8 && frontOf(w.notes.back()) == Front::other, "moves, no keys"); }
  // The key does not wait for the lock app to be in front. Where a window of the user's seems to be, the display is woken first.
  for (unsigned before : {0u, 1u, 9u}) require(keyMay(Front::lockApp, before) && keyMay(Front::nothing, before) && keyMay(Front::lockShell, before) && keyMay(Front::other, before) == (before > 0), "when it is pressed");
  // A Windows that locked itself minutes after its display went off (run 53068470939 of win11-qa): the lock's own hidden window is in front, the first key only
  // wakes the display and brings the clock, the second one takes it away. So it is looked at again after each key.
  { World w; w.state(Session::locked, false); w.lifted = {Front::lockShell, false, true}; std::vector<uint64_t> at; std::vector<Front> told;
    w.each = [&](World& x) {
      if (x.lifts.size() > at.size()) { at.push_back(x.now); told.push_back(frontOf(x.notes.back())); x.lifted.front = Front::lockApp; }
      if (at.size() == 2 && x.now >= at[1] + 42) x.state(Session::locked, true);
      if (x.now > 9000) x.isStopped = true;
    };
    require(w.run() == HelperExit::transportClosed && w.lifts == std::vector<unsigned>({0, 1}) && at[0] - 1000 <= settledMs + 60 && at[1] - at[0] >= liftMs && at[1] - at[0] <= liftMs + 60, "a second key, not before the first had its time, and no third");
    require(told == std::vector<Front>({Front::lockShell, Front::lockApp}) && stepsOf(w.notes.back()) == 2u && sightOf(w.notes.back()) == Sight::lockScreen && w.frames == 1, "what each found in front; and the lock screen is shown"); }
  { World w; w.state(Session::locked, false); w.lifted = {Front::other, true, false}; w.each = [](World& x) { if (x.lifts.size() == 1) x.lifted = {Front::lockShell, false, true}; if (x.lifts.size() == 2) x.state(Session::locked, true); if (x.ticks == 400) x.isStopped = true; };
    (void)w.run(); bool told = false; for (const uint32_t n : w.notes) told |= sightOf(n) == Sight::desktop && frontOf(n) == Front::lockShell;
    require(told && w.lifts == std::vector<unsigned>({0, 1}) && stepsOf(w.notes.back()) == (1u | 1u << 8) && w.frames == 1, "Windows' own hidden window in front: a key all the same, and it says so"); }
  // A press of the person asks for the next try at once.
  { World w; w.state(Session::locked, false); uint64_t pressed = 0; size_t before = 0;
    w.each = [&](World& x) { if (!pressed && x.now > 12000 && x.lifts.size() > 10) { pressed = x.now; before = x.lifts.size(); x.incoming = {key}; } if (pressed && x.now > pressed + 100) x.isStopped = true; };
    (void)w.run(); require(w.lifts.size() == before + 1 && w.injected.empty(), "a key pressed in the client is a wish, not a key for the desktop"); }
  // At the unlock the desktop has the input a moment before the flag says so: no key goes there.
  { World w; w.each = [](World& x) { if (x.ticks == 10) x.state(Session::locked, false); if (x.ticks == 30) x.state(Session::unlocked, false); };
    require(w.run() == HelperExit::opened && w.lifts.empty() && w.released >= 2, "the flag comes later than the desktop"); }
  // And the other way round: the flag first. Its picture goes on, its input does not.
  { World w; w.each = [](World& x) { if (x.ticks == 10) { x.state(Session::unlocked, true); x.incoming = {key}; x.screen[0] = 9; } if (x.ticks == 40) x.state(Session::unlocked, false); };
    require(w.run() == HelperExit::opened && w.injected.empty() && w.frames == 2, "the lock screen while it leaves"); }
  // Flapping: locked, open, locked, open, each for a moment.
  { World w; w.each = [](World& x) { const int phase = x.ticks / 6 % 4; if (x.ticks < 200) x.state(phase == 1 ? Session::unlocked : Session::locked, phase != 3); else x.state(Session::unlocked, false); };
    require(w.run() == HelperExit::opened && w.lifts.empty(), "a lock that comes and goes is followed, not fought"); }
  { World w; w.each = [](World& x) { if (x.ticks == 10) { x.seen.sid = other; x.incoming = {key}; } };
    require(w.run() == HelperExit::scopeLost && w.injected.empty(), "a user switch while locked ends it at once"); }
  { World w; w.each = [](World& x) { if (x.ticks == 10) x.seen.state = Session::nobody; }; require(w.run() == HelperExit::scopeLost, "so does a sign-out"); }
  { World w; w.each = [](World& x) { if (x.ticks == 10) x.seen.state = Session::unknown; }; require(w.run() == HelperExit::scopeLost && w.now >= 1000 + waitMs, "what stays unsaid ends it after a while"); }
  { World w; w.each = [](World& x) { if (x.ticks == 10) x.state(Session::unlocked, true); }; require(w.run() == HelperExit::opened && w.now < 1000 + leavingMs + 1000, "a prompt that came right after the unlock is not this helper's"); }
  { World w; w.config.sid.clear(); require(w.run() == HelperExit::badConfig, "no user, no helper"); }
  { World w; w.takes = false; require(w.run() == HelperExit::transportClosed, "nobody takes the picture"); }
}

// The worker's side of that helper.
using namespace std::chrono_literals;
struct Section {
  std::vector<uint32_t> bytes; uint32_t w, h;
  Section(uint32_t width, uint32_t height) : bytes((secure::ipc::sectionBytes(width, height) + 3) / 4), w(width), h(height) { secure::ipc::writerInit(data(), w, h); }
  uint8_t* data() { return reinterpret_cast<uint8_t*>(bytes.data()); }
  std::shared_ptr<const uint8_t> view() { return {data(), [](const uint8_t*) {}}; }
  void frame(uint8_t value) { const std::vector<uint8_t> p(size_t(w) * h * 4, value); secure::ipc::writeFrame(data(), p.data(), w, h); }
  void alive(uint32_t note = 0) { secure::ipc::writeNote(data(), note); secure::ipc::writeAlive(data()); }
};
std::vector<uint32_t> kinds(const LockFeed::Tick& tick) { std::vector<uint32_t> all; for (unsigned i = 0; i < tick.recordCount; ++i) all.push_back(tick.records[i] & 255u); return all; }
void feeds() {
  const LockFeed::Clock::time_point t0{}; const auto at = [&](int ms) { return t0 + std::chrono::milliseconds(ms); };
  {
    LockFeed feed(41, t0); Section one(64, 32);
    auto tick = feed.tick(at(0), true); require(tick.request == 42 && !tick.notice && !feed.has(), "a helper is asked for at once, and its number goes on from the one before");
    feed.attach(one.view(), 64, 32, 41, at(10)); require(!feed.attached(), "the answer to an older request");
    feed.attach(one.view(), 64, 32, 42, at(20)); require(feed.attached() && !feed.tick(at(30), true).first, "attached, no picture yet");
    one.frame(5); one.alive(); tick = feed.tick(at(120), true);
    require(tick.first && tick.fresh && !tick.notice && !tick.turned && kinds(tick) == std::vector<uint32_t>{uint32_t(Record::picture)} && tick.records[0] >> 8 == 120 && feed.frame().size() == 64 * 32 * 4 && feed.width() == 64, "its first picture, and how long that took");
    // Still for a minute: only the heartbeat, and the picture stays.
    for (int ms = 200; ms < 60000; ms += 100) { one.alive(); tick = feed.tick(at(ms), true); require(!tick.notice && !tick.fresh && !tick.request && !tick.recordCount, "a still lock screen"); }
    // Windows' lock app comes back over it: nothing new to see, so the notice, until it is lifted again.
    for (int ms = 60000; ms <= 61600; ms += 100) { one.alive(note(Sight::lockApp, 1, 0, Front::lockApp)); tick = feed.tick(at(ms), true); if (ms == 60000) require(kinds(tick) == std::vector<uint32_t>{uint32_t(Record::covered)} && tick.records[0] >> 8 == 1, "covered by the lock app"); }
    require(tick.notice, "a notice after a while");
    one.alive(note(Sight::lockScreen, 2, 0, Front::lockApp)); tick = feed.tick(at(61700), true);
    require(!tick.notice && tick.turned && tick.fresh && kinds(tick) == std::vector<uint32_t>{uint32_t(Record::lifted)} && tick.records[0] >> 8 == 2, "lifted: the lock screen again, as a key frame");
    // The helper is lost: said, a new one at once (it had shown something for long), the picture stays meanwhile.
    secure::ipc::writeState(one.data(), secure::ipc::stateFailed); tick = feed.tick(at(61800), true);
    require(tick.drop && tick.request == 43 && !tick.notice && kinds(tick) == std::vector<uint32_t>{uint32_t(Record::helperLost)}, "a helper that is lost while locked is replaced");
    Section two(64, 32); feed.attach(two.view(), 64, 32, 43, at(61900)); two.frame(6); two.alive(); tick = feed.tick(at(61950), true); require(tick.first && !tick.recordCount && feed.frame()[0] == 6, "the next one shows it");
    // It goes by itself after the unlock: nothing is lost, and nothing more is asked.
    secure::ipc::writeState(two.data(), secure::ipc::stateEnded); tick = feed.tick(at(62000), false);
    require(tick.drop && !tick.request && !tick.recordCount && !tick.notice, "its ordinary end"); tick = feed.tick(at(70000), false); require(!tick.request && !tick.notice && feed.has(), "the last picture stays until the desktop's");
    require(feed.tick(at(70010), true).request == 44, "locked again: the next one at once");
  }
  {
    // None comes: a notice after a second and a half, and another try every five seconds.
    LockFeed feed(0, t0); auto tick = feed.tick(at(0), true); feed.denied(1, at(5)); tick = feed.tick(at(10), true);
    require(!tick.request && kinds(tick) == std::vector<uint32_t>{uint32_t(Record::helperFailed)}, "no helper");
    tick = feed.tick(at(1500), true); require(tick.notice && tick.turned && kinds(tick) == std::vector<uint32_t>{uint32_t(Record::notice)}, "the notice");
    int asked = 0; for (int ms = 1510; ms < 60000; ms += 50) { tick = feed.tick(at(ms), true); require(tick.notice, "it stays"); if (tick.request) { ++asked; feed.denied(tick.request, at(ms)); } }
    require(asked >= 10 && asked <= 12, "twelve a minute at most");
    // The service that does not answer at all is asked again too, and the one that comes at last is shown.
    int then = 60000; const uint32_t last = feed.number(); while (feed.number() < last + 2 && then < 80000) tick = feed.tick(at(then += 50), true);
    require(feed.number() == last + 2 && then > 69000 && then < 70000, "no answer for four seconds, and five more");
    Section late(128, 72); feed.attach(late.view(), 128, 72, feed.number(), at(then)); late.frame(1); late.alive(); tick = feed.tick(at(then + 10), true); require(tick.first && !tick.notice && tick.turned && feed.width() == 128, "one that comes at last is shown");
    // It stands still: no heartbeat for three seconds.
    for (int ms = 100; ms < 3300; ms += 100) tick = feed.tick(at(then + ms), true);
    require(!feed.attached() && !tick.request, "a helper that stands still is given up");
  }
  {
    DesktopBack back(at(1000));
    require(!back.look(false, true, at(0)) && !back.look(true, false, at(10)) && !back.look(true, true, at(20)) && !back.look(true, true, at(500)), "not before its time");
    require(back.look(true, true, at(1000)) && !back.look(true, true, at(1100)) && back.look(true, true, at(1700)), "then, and once more when nothing comes of it");
    require(!back.look(true, false, at(1750)) && !back.look(true, true, at(1760)) && !back.look(true, true, at(1800)) && back.look(true, true, at(2500)), "a prompt that came up begins it anew");
  }
}

// The service's helper for the lock: the same bridge, its own purpose.
void purposes() {
  {
    auto line = secure::worker::requestJson("s", 7, {0, 0, 640, 400, 0, 0}); line.pop_back(); line += ",\"purpose\":\"lock\"}";
    const auto args = secure::parseHelperRequest(parse(line)); require(args && args->width == 640 && args->height == 400 && parse(line).get("purpose").string() == purpose, "the size of the stream's picture, no display named");
  }
  // Its command line is the other helper's but for the first word, and neither takes the other's.
  const wchar_t* argv[] = {L"MultitapHost.exe", secure::lockStreamHelperVerb, L"--session", L"3", L"--sid", L"S-1-5-21-1-2-3-1001", L"--adapter", L"0:0", L"--rect", L"0,0,640,400", L"--section", L"100", L"--event", L"104", L"--input", L"108", L"--worker", L"112"};
  const auto parsed = secure::entry::parseCommand(int(std::size(argv)), argv, secure::lockStreamHelperVerb);
  require(parsed && parsed->session == 3 && parsed->sid == me && parsed->output.width == 640 && parsed->output.height == 400, "the helper's own command line");
  require(!secure::entry::parseCommand(int(std::size(argv)), argv), "which the helper of a UAC prompt does not take");
  require(std::wstring(secure::lockStreamHelperVerb) != secure::secureDesktopHelperVerb, "two helpers, two words");
  for (const uint32_t what : {1u, 2u, 7u}) require(workerRow(record(Record(what), 1234)).time && workerRow(record(Record(what), 1234)).value == 1234 && workerRow(record(Record(what), 1234)).ok, "times");
  require(!workerRow(record(Record::helperLost, 2)).ok && !workerRow(record(Record::helperFailed, 0)).ok && !workerRow(record(Record::retried, 1)).ok && workerRow(record(Record::covered, 1)).ok && !workerRow(record(Record::covered, 1)).time, "and what went wrong");
}

// The worker itself: its lock loop, a real encoder and section, and Windows as this test says it is.
struct Worker {
  std::mutex mutex; std::condition_variable changed;
  std::vector<std::string> texts; struct Video { uint64_t pts; bool key; size_t at; }; std::vector<Video> videos; std::vector<uint8_t> first; std::vector<std::pair<uint32_t, uint32_t>> records;
  std::atomic<bool> unlocked{false}, desktop{false}, answers{true}; uint32_t asked = 0;
  HANDLE section = nullptr, event = nullptr; uint8_t* view = nullptr; uint32_t width = 0, height = 0;
  std::string id = "s1"; std::atomic<int> desk{-1}; std::atomic<int> drawn{0};  // the desktop's colour (-1: Windows gives no picture of it)
  Agent agent;
  Worker() : agent([](const std::wstring&) {}, nullptr, [this](bool text, std::vector<uint8_t> bytes) { take(text, std::move(bytes)); }) { begin(); }
  // What it injects goes to `inject`, on a desktop of that size.
  Worker(RemoteInput::Injector inject, RemotePointerBounds bounds) : agent([](const std::wstring&) {}, [this](bool text, std::vector<uint8_t> bytes) { take(text, std::move(bytes)); }, std::move(inject), std::move(bounds)) { begin(); }
  void begin() {
    agent.captureDiagnostic([this](uint32_t stage, uint32_t value) { std::lock_guard lock(mutex); records.push_back({stage, value}); });
    agent.lockLook(look());
  }
  Agent::LockLook look() {
    Agent::LockLook own;
    own.unlocked = [this] { return unlocked.load(); }; own.desktop = [this] { return desktop.load(); };
    own.picture = [this](std::vector<uint8_t>& out, int w, int h, RECT& area) {
      const int colour = desk; if (colour < 0) return false;
      out.assign(size_t(w) * h * 4, uint8_t(colour)); area = {0, 0, 1920, 1080}; ++drawn; return true; };
    return own;
  }
  ~Worker() { agent.stop(); closeSection(); }
  void closeSection() { if (view) UnmapViewOfFile(view); if (section) CloseHandle(section); if (event) CloseHandle(event); view = nullptr; section = event = nullptr; }
  void take(bool text, std::vector<uint8_t> bytes) {
    std::lock_guard lock(mutex);
    if (text) { texts.emplace_back(bytes.begin(), bytes.end()); }
    else if (bytes.size() > 12 && bytes[0] == 1) { uint64_t pts = 0; for (int i = 7; i >= 0; --i) pts = pts << 8 | bytes[size_t(4 + i)]; if (videos.empty()) first.assign(bytes.begin() + 12, bytes.end()); videos.push_back({pts, (bytes[1] & 1) != 0, texts.size()}); }
    changed.notify_all();
  }
  template <class F> bool wait(F ready, int ms = 8000) { std::unique_lock lock(mutex); return changed.wait_for(lock, std::chrono::milliseconds(ms), ready); }
  bool has(const std::string& part, size_t from = 0) { for (size_t i = from; i < texts.size(); ++i) if (texts[i].find(part) != std::string::npos) return true; return false; }
  size_t where(const std::string& part) { for (size_t i = 0; i < texts.size(); ++i) if (texts[i].find(part) != std::string::npos) return i; return SIZE_MAX; }
  // The service's answer to the newest request: duplicated handles, as it gives them.
  void grant() {
    Json request; { std::lock_guard lock(mutex); for (const auto& t : texts) if (t.find("worker.secure.request") != std::string::npos) request = parse(t); }
    closeSection(); width = uint32_t(request.get("rect").get("width").number()); height = uint32_t(request.get("rect").get("height").number());
    section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(secure::ipc::sectionBytes(width, height)), nullptr); event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    view = static_cast<uint8_t*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0)); secure::ipc::writerInit(view, width, height);
    HANDLE forSection = nullptr, forEvent = nullptr; DuplicateHandle(GetCurrentProcess(), section, GetCurrentProcess(), &forSection, FILE_MAP_READ, FALSE, 0); DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &forEvent, SYNCHRONIZE, FALSE, 0);
    agent.localControl("{\"type\":\"worker.secure.ready\",\"sessionId\":" + jsonQuote(id) + ",\"seq\":" + std::to_string(int(request.get("seq").number())) + ",\"section\":" + std::to_string(uintptr_t(forSection)) + ",\"event\":" + std::to_string(uintptr_t(forEvent)) + ",\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + '}');
  }
  void frame(uint8_t value) { const std::vector<uint8_t> p(size_t(width) * height * 4, value); secure::ipc::writeFrame(view, p.data(), width, height); secure::ipc::writeAlive(view); SetEvent(event); }
};
std::string start(bool marked, int epoch = 1, bool console = false) {
  return std::string(R"({"type":"session.start","sessionId":"s1","mode":"stream","resizeProtocol":"epoch-v1","requestId":"r1","resizeId":"z1","epoch":)") + std::to_string(epoch) + (marked ? R"(,"lockStreamProtocol":"lock-stream-v1")" : "") + (console ? R"(,"hasConsole":true)" : "") +
    R"(,"width":640,"height":400,"fps":60,"bitrate":4000000,"audio":false,"monitor":"0","captureLeft":0,"captureTop":0,"captureWidth":640,"captureHeight":400,"displayDeviceName":"","captureDisplays":[{"left":0,"top":0,"right":640,"bottom":400,"name":"\\\\.\\NOTHERE9","identity":"none"}]})";
}
// A stream that is opened while Windows is locked: what the worker is told, what its picture says, and that it is what was asked for.
void opened() {
  const auto source = parse(R"({"type":"session.start","sessionId":"00000000-0000-4000-8000-000000000001","mode":"stream","resizeProtocol":"epoch-v1","epoch":0,"lockStreamProtocol":"lock-stream-v1","monitor":"0","width":1280,"height":720,"fps":60,"bitrate":4000000,"audio":false,
    "initialViewport":{"protocol":"epoch-v1","sessionId":"00000000-0000-4000-8000-000000000001","requestId":"r1","resizeId":"00000000-0000-4000-8000-000000000002","monitor":"0","width":1600,"height":900,"fps":60,"epoch":1}})");
  const auto request = initialViewportRequest(source); require(request.has_value(), "a start like the app's");
  const auto command = openedLocked(source, request, uint32_t(request->width), uint32_t(request->height));
  require(!hasInitialViewport(command) && request->matches(command) && command.get("width").number() == 1280 && command.get("captureWidth").number() == 1600 && command.get("displayDeviceName").string().empty() && requested(command), "the capture's own command, with the size asked for and no display");
  require(parse(startMessage(jsonObject(source))).get("type").string() == workerStart && parse(startMessage(jsonObject(source))).get("sourceCommand").get("sessionId").string() == request->sessionId, "told with the Broker's own words");
  Worker w; w.id = request->sessionId; w.agent.lockScreen(command);
  require(w.wait([&] { return w.has("worker.secure.request"); }), "the lock screen is asked for"); w.grant(); w.frame(60);
  require(w.wait([&] { return !w.videos.empty(); }), "and shown");
  Json info; { std::lock_guard lock(w.mutex); info = parse(w.texts[w.where("\"stream.info\"")]); }
  InitialViewportCompletion gate; require(gate.arm(source, true) && !gate.acceptMetadata(info, DisplayState{}, true), "an ordinary start takes no picture before its display");
  require(!gate.acceptLockScreen(info, false) && gate.pending(), "nor one of another console");
  require(gate.acceptLockScreen(info, true) && gate.complete() && !gate.acceptLockScreen(info, true), "the lock screen answers the size that was asked for, once");
  for (const char* field : {"sourceWidth", "sourceHeight", "fpsTarget", "epoch", "width"}) {
    InitialViewportCompletion other_; (void)other_.arm(source, true); auto wrong = info; streamField(wrong, field, double(1602));
    require(!other_.acceptLockScreen(wrong, true), "any other size or identity does not");
  }
}
// The display could not be prepared after the unlock: the desktop as it is, in the picture the stream has, until it is locked again.
void asItIs() {
  Worker w; const auto command = parse(start(true)); w.agent.lockScreen(command);
  require(w.wait([&] { return w.has("worker.secure.request"); }), "locked"); w.grant(); w.frame(50); require(w.wait([&] { return !w.videos.empty(); }), "the lock screen");
  w.unlocked = w.desktop = true; require(w.wait([&] { return w.has("worker.lock.back"); }), "unlocked");
  const auto backs = [&] { std::lock_guard lock(w.mutex); int n = 0; for (const auto& t : w.texts) n += t.find("worker.lock.back") != std::string::npos; return n; };
  w.agent.suspendStreaming(); const size_t texts = [&] { std::lock_guard lock(w.mutex); return w.texts.size(); }(), videos = [&] { std::lock_guard lock(w.mutex); return w.videos.size(); }(); const int before = backs();
  w.desk = 120; w.agent.desktopAsItIs(command); require(!w.agent.lockShown(), "no lock screen: the desktop");
  require(w.wait([&] { return w.videos.size() > videos; }), "in the same stream"); { std::lock_guard lock(w.mutex); require(w.videos[videos].key && w.videos[videos].pts > w.videos[videos - 1].pts && w.has("\"sourceWidth\":640", texts) && w.has("\"epoch\":1", texts), "with a key frame, at the size the stream has"); }
  const size_t shown = [&] { std::lock_guard lock(w.mutex); return w.videos.size(); }(); w.desk = 200; require(w.wait([&] { return w.videos.size() > shown; }), "and it goes on with the desktop");
  std::this_thread::sleep_for(900ms); require(backs() == before && w.drawn > 15 && !w.has("stream.unavailable"), "nothing more is said of the unlock");
  { std::lock_guard lock(w.mutex); require(!w.has("worker.secure.request", texts) && !w.has("worker.lock.away", texts), "no helper, and nothing gives way"); }
  // Its display is tried once more: the pictures go on, each second one that a client which skipped some can begin with. Before and after, none.
  const auto keys = [&](size_t from) { std::lock_guard lock(w.mutex); int n = 0; for (size_t i = from; i < w.videos.size(); ++i) n += w.videos[i].key; return n; };
  const auto count = [&] { std::lock_guard lock(w.mutex); return w.videos.size(); };
  const auto paint = [&](int ms) { for (int i = 0; i < ms; i += 50) { w.desk = 100 + i / 50 % 100; std::this_thread::sleep_for(50ms); } };
  size_t from = count(); paint(1300); require(keys(from) == 0 && count() > from, "no key frame by itself");
  w.agent.lockPreparing(true); const auto asked = std::chrono::steady_clock::now(); from = count(); require(w.wait([&] { for (size_t i = from; i < w.videos.size(); ++i) if (w.videos[i].key) return true; return false; }, 900), "one at once"); paint(2300); const int most = 2 + int((std::chrono::steady_clock::now() - asked) / 1s); require(keys(from) >= 3 && keys(from) <= most && count() > from + 20, "then one a second");
  w.agent.lockPreparing(false); paint(200); from = count(); paint(1300); require(keys(from) == 0 && count() > from, "and no more after it"); require(!w.has("stream.unavailable") && !w.has("worker.lock.away", texts), "the same stream all the while");
  // Locked again: the lock screen takes its place, and no picture of the desktop is made any more.
  w.unlocked = w.desktop = false; require(w.wait([&] { return w.has("worker.lock.away", texts); }), "it gives way to the lock"); require(!w.has("stream.unavailable") && !w.has("stream.resize.failed"), "and does not end");
  const int drawn = w.drawn; w.agent.lockScreen(command); require(w.wait([&] { return w.has("worker.secure.request", texts); }), "the lock screen again"); w.grant(); w.frame(51);
  const size_t last = [&] { std::lock_guard lock(w.mutex); return w.videos.size(); }(); w.frame(90); require(w.wait([&] { return w.videos.size() > last; }) && w.drawn == drawn, "alone");
}
// The desktop as it is, with bars beside it in the picture: the client's mouse goes where the person sees it. The area with the bars reached
// beyond the desktop, and there every place is refused: the keys worked and the mouse did not (GitHub 53103701158, Windows Server 2025).
void bars() {
  std::mutex mutex; std::vector<MOUSEINPUT> taken;
  Worker w([&](INPUT& input) { std::lock_guard lock(mutex); if (input.type == INPUT_MOUSE) taken.push_back(input.mi); return 1u; }, [] { return RECT{0, 0, 1920, 1080}; });
  w.unlocked = w.desktop = true; w.desk = 120; w.agent.desktopAsItIs(parse(start(true)));
  require(w.wait([&] { return !w.videos.empty() && w.has("worker.input.area"); }), "the desktop, and where it is");
  sysinput::ServiceSystemInput service;
  { std::lock_guard lock(w.mutex); for (const auto& text : w.texts) if (text.find("worker.input.area") != std::string::npos) require(service.consume(parse(text), "s1"), "the service hears where"); }
  // 1920x1080 in 640x400: 640x360, 20 lines down.
  struct Place { double x, y; int atX, atY; const char* why; };
  for (const auto& [x, y, atX, atY, why] : {Place{0.5, 0.5, 960, 540, "the middle"}, Place{0.25, 0.725, 480, 810, "a place beside it"}, Place{0, 20 / 399., 0, 0, "the first pixel"}, Place{1, 379 / 399., 1919, 1079, "the last one"}, Place{0.75, 0.01, 1440, 0, "on a bar: the nearest edge"}}) {
    auto press = parse("{\"type\":\"input\",\"sessionId\":\"s1\",\"event\":\"button\",\"button\":\"left\",\"down\":true,\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) + '}');
    { std::lock_guard lock(mutex); taken.clear(); }
    service.onPicture(press); require(!service.route(press), "no injector: the worker's own"); w.agent.localControl(jsonObject(press));
    std::lock_guard lock(mutex); require(taken.size() == 1 && (taken[0].dwFlags & MOUSEEVENTF_LEFTDOWN), "a press in the picture is taken");
    const int inX = int(int64_t(taken[0].dx) * 1920 >> 16), inY = int(int64_t(taken[0].dy) * 1080 >> 16); require(std::abs(inX - atX) <= 3 && std::abs(inY - atY) <= 3, why);
  }
  // Files put down go by the picture too.
  const auto drop = w.agent.dropPoint(0.25, 0.725, ""); require(drop && std::abs(drop->x - 480) <= 3 && std::abs(drop->y - 810) <= 3, "and so do files");
}
// The service's word of a lock comes while the capture of the desktop is failing for that same lock (GitHub 53090968226, Windows
// Server 2025: the stream ended 35 ms after "locked"). The lock screen takes its place; nobody's end is told.
void crossed() {
  Worker w; std::atomic<int> failing{0}; auto look = w.look();
  look.unlocked = [&] { if (w.unlocked) return true; if (w.desk >= 0 && !failing++) std::this_thread::sleep_for(400ms); return false; };
  w.agent.lockLook(look); const auto command = parse(start(true)); w.unlocked = w.desktop = true; w.desk = 120; w.agent.desktopAsItIs(command);
  require(w.wait([&] { return !w.videos.empty(); }), "the desktop is in the stream");
  w.unlocked = w.desktop = false; for (int i = 0; i < 500 && !failing; ++i) std::this_thread::sleep_for(2ms); require(failing > 0, "its capture sees the lock");
  w.agent.lockScreen(command); require(w.wait([&] { return w.has("worker.secure.request"); }), "and the service has said so already");
  std::lock_guard lock(w.mutex); require(!w.has("stream.unavailable") && !w.has("stream.resize.failed"), "the stream does not end"); require(!w.has("worker.lock.away"), "and the lock screen is not asked for twice");
}
// A desktop without a sound device (substituted devices), opened at its lock screen: nothing is heard there, so nothing is said of a missing
// device; the client would tell its user for good. It is said where the desktop itself is shown, and the service hears of it only then.
void silentDesktop() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); struct Uninit { HRESULT com; ~Uninit() { if (SUCCEEDED(com)) CoUninitialize(); } } uninit{com};
  soundfixture::Devices sound;
  for (const bool asked : {true, false}) {
    Worker w; auto text = start(true); if (asked) { const std::string off = "\"audio\":false"; text.replace(text.find(off), off.size(), "\"audio\":true"); } const auto command = parse(text);
    const auto available = [&](size_t from) { std::lock_guard lock(w.mutex); for (size_t i = from; i < w.texts.size(); ++i) if (w.texts[i].find("\"stream.info\"") != std::string::npos) return int(parse(w.texts[i]).get("audio").get("available").boolean()); return -1; };
    w.agent.lockScreen(command); require(w.wait([&] { return w.has("worker.secure.request"); }), "locked"); w.grant(); w.frame(50); require(w.wait([&] { return !w.videos.empty(); }), "the lock screen");
    require(available(0) == int(asked), "the lock screen of a stream with sound said that there is none"); std::this_thread::sleep_for(600ms);
    { std::lock_guard lock(w.mutex); require(!w.has("worker.speaker.output"), "a speaker was asked for at the lock screen"); }
    w.unlocked = w.desktop = true; require(w.wait([&] { return w.has("worker.lock.back"); }), "unlocked"); w.agent.suspendStreaming(); const size_t texts = [&] { std::lock_guard lock(w.mutex); return w.texts.size(); }();
    w.desk = 120; w.agent.desktopAsItIs(command); require(w.wait([&] { return w.has("\"stream.info\"", texts); }) && available(texts) == 0, "the desktop without a device");
    if (asked) require(w.wait([&] { return w.has("worker.speaker.output", texts); }), "the service did not hear of the desktop's missing device");
  }
}
void worker() {
  {
    Worker w; const auto command = parse(start(true));
    // Windows is locked as the stream starts: no capture, no end, a word to the service instead.
    w.agent.localControl(start(true));
    require(w.wait([&] { return w.has("worker.lock.away"); }), "a marked start on a locked Windows gives way");
    require(!w.has("stream.unavailable") && !w.has("stream.resize.failed") && !w.has("stream.info"), "and the client hears of no failure");
    w.agent.lockScreen(command); require(w.agent.lockShown(), "the lock screen instead");
    require(w.wait([&] { return w.has("worker.secure.request"); }), "its helper is asked for");
    { std::lock_guard lock(w.mutex); const auto request = parse(w.texts[w.where("worker.secure.request")]); require(request.get("purpose").string() == "lock" && request.get("rect").get("width").number() == 640 && request.get("rect").get("height").number() == 400, "for the lock, at the size of the stream's picture"); }
    w.grant(); std::this_thread::sleep_for(60ms); { std::lock_guard lock(w.mutex); require(w.videos.empty() && !w.has("stream.info"), "nothing is said before there is a picture"); }
    w.frame(80); require(w.wait([&] { return !w.videos.empty(); }), "the lock screen is in the stream");
    { std::lock_guard lock(w.mutex); require(w.videos[0].key && w.where("stream.info") < w.videos[0].at && w.has("\"epoch\":1") && w.has("\"sourceWidth\":640"), "announced in the stream's own epoch and size, with a key frame"); require(w.has("worker.secure.active"), "and the client's input goes to it"); }
    const size_t before = [&] { std::lock_guard lock(w.mutex); return w.videos.size(); }();
    w.frame(160); require(w.wait([&] { return w.videos.size() > before; }), "a change is shown");
    w.agent.lockScreen(command); require(w.agent.lockShown(), "told twice"); { std::lock_guard lock(w.mutex); size_t infos = 0; for (const auto& t : w.texts) infos += t.find("\"stream.info\"") != std::string::npos; require(infos == 1, "nothing begins anew"); }
    { std::lock_guard lock(w.mutex); require(!w.has("worker.lock.back"), "nothing about the desktop yet"); }
    w.unlocked = true; std::this_thread::sleep_for(400ms); { std::lock_guard lock(w.mutex); require(!w.has("worker.lock.back"), "the flag alone is not the desktop"); }
    w.desktop = true; require(w.wait([&] { return w.has("worker.lock.back"); }), "both are");
    const size_t texts = [&] { std::lock_guard lock(w.mutex); return w.texts.size(); }(); const uint64_t last = [&] { std::lock_guard lock(w.mutex); return w.videos.back().pts; }();
    w.agent.suspendStreaming(); { std::lock_guard lock(w.mutex); require(w.has("worker.secure.stop", texts - 1) || w.has("worker.secure.stop"), "its helper is let go of"); }
    // Locked again in the same epoch: its pictures count on, so no client sees time run backwards.
    w.unlocked = w.desktop = false; w.agent.lockScreen(command); require(w.wait([&] { int n = 0; for (const auto& t : w.texts) n += t.find("worker.secure.request") != std::string::npos; return n == 2; }), "asked again"); w.grant(); w.frame(30);
    const size_t shown = before; (void)shown; require(w.wait([&] { return w.videos.back().pts > last; }), "the next pictures come after the ones before"); { std::lock_guard lock(w.mutex); for (size_t i = 1; i < w.videos.size(); ++i) require(w.videos[i].pts > w.videos[i - 1].pts, "in order"); }
    // The desktop does not come back at once: six tries, then the truth.
    w.agent.suspendStreaming(); w.unlocked = true;
    for (int i = 1; i <= 7; ++i) {
      const size_t from = [&] { std::lock_guard lock(w.mutex); return w.texts.size(); }(); w.agent.localControl(start(true));
      require(w.wait([&] { return w.has("worker.lock.away", from) || w.has("stream.unavailable", from) || w.has("stream.resize.failed", from); }), "an answer");
      std::lock_guard lock(w.mutex); require(w.has("worker.lock.away", from) == (i <= 6), i <= 6 ? "a capture that cannot begin yet waits at the lock screen" : "and not for ever");
    }
    { std::lock_guard lock(w.mutex); unsigned retried = 0; for (const auto& r : w.records) retried += r.first == recordStage && (r.second & 255u) == uint32_t(Record::retried); require(retried == 6, "each try is recorded"); }
  }
  {
    // No helper: the notice, and the stream goes on. A VM's names its Console: another picture than a PC's.
    const auto said = [](bool console) { Worker w; w.agent.lockScreen(parse(start(true, 1, console))); require(w.wait([&] { return !w.videos.empty(); }), "a notice"); std::lock_guard lock(w.mutex); return w.first; };
    const auto pc = said(false); require(pc == said(false) && pc != said(true), "a PC's words, and a VM's");
    Worker w; w.agent.lockScreen(parse(start(true)));
    require(w.wait([&] { return w.has("worker.secure.request"); }), "asked"); w.agent.localControl(R"({"type":"worker.secure.failed","sessionId":"s1","seq":1})");
    require(w.wait([&] { return !w.videos.empty(); }, 6000) && !w.has("stream.unavailable"), "a notice instead of the end");
    { std::lock_guard lock(w.mutex); bool failed = false, notice = false; for (const auto& r : w.records) if (r.first == recordStage) { failed |= (r.second & 255u) == uint32_t(Record::helperFailed); notice |= (r.second & 255u) == uint32_t(Record::notice) && r.second >> 8 >= 1400; } require(failed && notice, "recorded with its time"); }
  }
  {
    // An open Windows with its clock over the desktop: taken away before the first picture, for a marked stream only and once in a session.
    // Without one, as on a PC with "Don't lock automatically" on, such a stream does nothing at all: no mouse, no key, no time, no record.
    // Only where the display is off is it turned on: there is no picture of a desktop without it.
    for (const int which : {0, 1, 2, 3, 4}) {
      const bool marked = which != 1 && which != 4, clock = which < 2, off = which > 2;
      Worker w; w.unlocked = w.desktop = true; std::atomic<int> wakes{0}, keys{0}, looks{0}; auto look = w.look(); look.front = [&] { ++looks; return clock && keys < 2 ? Front::lockApp : Front::other; }; look.dark = [&] { return off; }; look.wake = [&] { ++wakes; }; look.press = [&] { ++keys; }; w.agent.lockLook(look);
      w.agent.keepLayout([](const std::function<bool()>&) { return LayoutKept{}; });  // as in the session's worker: the displays are looked at by the capture's thread
      w.agent.localControl(start(marked)); require(w.wait([&] { return w.has("stream.info") || w.has("stream.resize.failed") || w.has("stream.unavailable") || w.has("worker.lock.away"); }, 15000), "an answer"); w.agent.suspendStreaming();
      w.agent.localControl(start(marked, 2)); require(w.wait([&] { return w.has("\"epoch\":2"); }, 15000), "a size later"); w.agent.suspendStreaming();
      require(keys == (marked && clock ? 2 : 0) && wakes == (marked && (clock || off) ? 1 : 0), !marked ? "an unmarked stream presses nothing and moves nothing" : clock ? "the display is woken, and the clock taken away" : off ? "the display is off: turned on, and no key" : "no clock: a marked stream presses nothing and moves nothing");
      require(clock || looks == (marked ? 1 : 0), "one look, and the stream begins");
      std::lock_guard lock(w.mutex); unsigned clocks = 0, lit = 0; for (const auto& r : w.records) if (r.first == recordStage) { clocks += (r.second & 255u) == uint32_t(Record::clock); lit += (r.second & 255u) == uint32_t(Record::lit); }
      require(clocks == (marked && clock ? 1u : 0u) && lit == (marked && off ? 1u : 0u), "and recorded, each only where there was one");
      if (marked && clock) for (const auto& r : w.records) require(r.first != recordStage || (r.second & 255u) != uint32_t(Record::clock) || r.second == lockstream::record(Record::clock, 2), "with its two keys");
    }
  }
  {
    // An unmarked stream on the same locked Windows: as ever.
    Worker w; w.agent.lockScreen(parse(start(false))); require(!w.agent.lockShown() && w.texts.empty(), "no lock screen without the marker");
    w.agent.localControl(start(false)); require(w.wait([&] { return w.has("stream.resize.failed") || w.has("stream.unavailable"); }) && !w.has("worker.lock.") && !w.has("worker.secure."), "it ends as it did");
  }
}
}  // namespace lock_stream_test

int main() {
  try {
    (void)SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    using namespace lock_stream_test;
    std::string silent;
    marker(); words(); sessions(); shapes(); around(); displays(); sas(); fingers(); clocks(); dark(); scopes(); helper(); feeds(); purposes(); worker(); opened(); asItIs(); bars(); crossed(); std::thread([&] { try { silentDesktop(); } catch (const std::exception& error) { silent = error.what(); } }).join(); if (!silent.empty()) throw std::runtime_error(silent);
    std::cout << "lock stream: " << checks << " checks passed\n"; return 0;
  } catch (const std::exception& error) { std::cerr << "lock stream FAILED after " << lock_stream_test::checks << " checks: " << error.what() << '\n'; return 1; }
}
