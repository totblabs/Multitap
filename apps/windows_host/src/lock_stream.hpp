#pragma once
// lock-stream-v1 (docs/remote-session-protocol.md "Lock screen in the stream"): a PC without a console of Proxmox's
// is streamed through its lock. A stream that runs when Windows locks goes on: it shows Windows' own lock screen, the
// person unlocks it there with the keyboard, the mouse or a finger, and the desktop comes back in the same stream.
// Windows' lock is never passed by, and only a session whose Broker put the marker into session.start has any of it:
// every other stream ends at a lock as it always did (the Host itself cannot tell a PC from a VM).
//
// Who does what:
//   * the service knows from Windows (WTS) that the session is locked; StreamLock keeps what was said to the client
//     and holds the client's input and sizes back while the desktop is not in the picture;
//   * the stream's worker, which cannot see Winlogon's desktop, ends its capture and runs its lock loop
//     (agent.hpp lockLoop) with the same encoder settings, in the same epoch. LockFeed says what that loop shows;
//   * the picture comes from a SYSTEM helper on winsta0\Winlogon (lock_stream_helper.hpp), and the client's input goes
//     to it from the service, never through the worker, as for a UAC prompt (secure_desktop_service.hpp).
//
// Pure logic: no Windows calls.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json_object.hpp"
#include "secure_desktop_ipc.hpp"
#include "stream_resize.hpp"  // resizeAcceptProtocol

namespace host::lockstream {

inline constexpr char protocol[] = "lock-stream-v1";
// session.start of a stream that may go through a lock. Independent outputs (tracks-v1) end at a lock as they did.
inline bool requested(const Json& start) {
  return start.get("type").string() == "session.start" && start.get("mode").string() == "stream" &&
         start.get("mediaProtocol").string() != "tracks-v1" && start.get("lockStreamProtocol").string() == protocol;
}

// Between the service and the stream's worker, never to the Broker.
inline constexpr char workerPrefix[] = "worker.lock.";
inline constexpr char workerStart[] = "worker.lock.start";    // to the worker, instead of the two steps of an ordinary start: Windows is locked ("sourceCommand")
inline constexpr char workerEnter[] = "worker.lock.enter";    // to the worker: show the lock screen
inline constexpr char workerLeave[] = "worker.lock.leave";    // to the worker: show the desktop again
inline constexpr char workerAway[] = "worker.lock.away";      // from it: the capture of the desktop gave way
inline constexpr char workerBack[] = "worker.lock.back";      // from it: unlocked, and its desktop has the input
inline constexpr char workerResult[] = "worker.lock.result";  // from it: what comes next is the desktop ("ok": at the size asked for), or, with "waits", it was locked again before that
inline constexpr char purpose[] = "lock";                     // "purpose" of its worker.secure.* messages
// deadline: until when a display may be prepared first (workerResizeDeadline).
inline std::string workerMessage(const char* type, const std::string& session, std::optional<bool> ok = std::nullopt, std::optional<int64_t> deadline = std::nullopt) {
  return std::string("{\"type\":\"") + type + "\",\"sessionId\":" + jsonQuote(session) + (ok ? std::string(",\"ok\":") + (*ok ? "true" : "false") : std::string()) + (deadline ? ",\"workerDeadlineMs\":" + std::to_string(*deadline) : std::string()) + '}';
}

// What the client hears (stream.lock).
enum class Said { none, locked, unlocked, ready, displayFailed };

// hostAction 310 was the Console of a locked PC (lock-console-v1, Host 1.1.121 and 1.1.122): its rows are still read, so the number
// is never given another meaning.

// hostAction 200 stage 266 (worker stage 66; 65 is encode_pace.hpp's): the lock of a stream. error says what, readyMs how long that took, cause
// a detail. 1 to 9 are the worker's (kind | value << 8 in its packet), 16 and above the service's own.
inline constexpr uint32_t recordStage = 66;
enum class Record : uint32_t {
  picture = 1,       // the lock screen came into the picture, ms after the worker was told
  notice = 2,        // a plain notice stood in for it, ms after that
  helperLost = 3,    // the helper ended or stood still; value: its last word (ipc state)
  helperFailed = 4,  // no helper could be started
  covered = 5,       // the user's desktop has the input of the locked session; value: what is in front there (Front)
  lifted = 6,        // the lock screen came out from under it; value: keys pressed | moves of the mouse << 8
  desktop = 7,       // unlocked, and the desktop has the input, ms after the worker was told
  retried = 8,       // the capture of the desktop could not begin after the unlock; value: which time
  clock = 9,         // Windows' clock lay over the unlocked desktop as the stream began; value: keys pressed | 256 where it stayed
  lit = 10,          // the display was off as the stream began at the open desktop: turned on, and no clock came
  locked = 16, unlocked = 17, ready = 18, displayFailed = 19,  // said to the client; readyMs since the one before
  startLocked = 20,  // a stream that was opened while Windows was locked; changed: the outputs had been verified since the service began
  prepared = 21      // its display may be prepared now, readyMs after the unlock; ok: the outputs are verified, otherwise it waited too long for that
};
inline constexpr Record recordOf(Said said) noexcept {
  return said == Said::locked ? Record::locked : said == Said::unlocked ? Record::unlocked : said == Said::ready ? Record::ready : Record::displayFailed;
}
// A worker's record as the service writes it: what, whether that is well, and its value, a time in ms or a detail.
struct WorkerRow { uint32_t what = 0, value = 0; bool ok = false, time = false; };
inline constexpr WorkerRow workerRow(uint32_t error) noexcept {
  const auto what = Record(error & 0xffu);
  return {error & 0xffu, error >> 8, what != Record::helperLost && what != Record::helperFailed && what != Record::retried && !(what == Record::clock && error >> 16),
          what == Record::picture || what == Record::notice || what == Record::desktop};
}
inline constexpr uint32_t record(Record what, uint64_t value) noexcept { return uint32_t(what) | uint32_t(std::min<uint64_t>(value, 0xffffffu)) << 8; }

inline const char* word(Said said) {
  switch (said) {
    case Said::locked: return "locked";
    case Said::unlocked: return "unlocked";
    case Said::ready: return "ready";
    case Said::displayFailed: return "display_failed";
    default: return "";
  }
}
inline std::string clientMessage(const std::string& session, Said said) {
  return "{\"type\":\"stream.lock\",\"sessionId\":" + jsonQuote(session) + ",\"state\":\"" + word(said) + "\"}";
}

// The report's fields that a lock changes, as they are for a stream: {"lockStream":{"protocol":...,"capabilities":{...}}}
// beside a report that says "locked" as it always did (docs/remote-session-protocol.md). One output, always.
struct ReportFacts { bool clipboard = false, drives = false, driveFs = false; std::string streamFields; uint32_t width = 0, height = 0; std::string modes; };
inline std::string reportCapabilities(const ReportFacts& facts) {
  const auto is = [](bool value) { return std::string(value ? "true" : "false"); };
  return "{\"interactiveSession\":true,\"streaming\":true,\"virtualDisplayReady\":true,\"virtualMonitorControl\":true,\"clipboard\":" + is(facts.clipboard) + ",\"clipboardSync\":" + is(facts.clipboard) +
         ",\"dynamicResolution\":true,\"viewportProvisioning\":true,\"viewportFailureReason\":\"none\",\"resizeProtocol\":\"epoch-v1\",\"resizeAcceptProtocol\":\"" + resizeAcceptProtocol + '"' + facts.streamFields +
         (facts.drives ? std::string(",\"driveProtocol\":\"drive-v1\"") + (facts.driveFs ? ",\"driveFs\":true" : "") : std::string(",\"driveUnavailableReason\":\"drive_webclient_unavailable\"")) +
         ",\"monitors\":[{\"id\":\"0\",\"width\":" + std::to_string(facts.width) + ",\"height\":" + std::to_string(facts.height) + ",\"primary\":true" + facts.modes + "}]}";
}
inline std::string reportField(const std::string& capabilities) { return std::string(",\"lockStream\":{\"protocol\":\"") + protocol + "\",\"capabilities\":" + capabilities + '}'; }
// Whether the lock screen asks for Ctrl+Alt+Del, which nobody can send from afar, before anything else: the policy decides, then the
// setting of the accounts' own window (netplwiz), and with neither a server asks and Windows 10 and 11 do not.
inline bool asksForSas(std::optional<uint32_t> policyDisabled, std::optional<uint32_t> ownDisabled, bool server) {
  if (policyDisabled) return *policyDisabled == 0;
  if (server) return true;
  return ownDisabled && *ownDisabled == 0;
}
inline std::string reportRefusal(const char* reason) { return std::string(",\"lockStream\":{\"protocol\":\"") + protocol + "\",\"reason\":\"" + reason + "\"}"; }

// The service's side of one stream. Any thread. Each call answers what has to be said to the client now, if anything,
// and never says the same twice in a row.
class StreamLock {
 public:
  struct Step { Said said = Said::none; uint64_t ms = 0; };  // ms since the step before it
  void begin(bool marked, uint64_t now) { std::lock_guard lock(mutex_); marked_ = marked; held_ = returning_ = left_ = false; last_ = Said::none; at_ = now; ok_ = true; }
  bool marked() const { return marked_; }
  // The desktop is not in the picture: no size is changed, and no input may reach it.
  bool held() const { return held_; }
  // Windows is locked (its own word), or the worker's capture gave way.
  Step locked(uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!marked_) return {};
    held_ = true; returning_ = left_ = false;
    return say(Said::locked, now);
  }
  // Windows is unlocked. Nothing where no lock was said: the lock was over before anybody heard of it.
  Step unlocked(uint64_t now) {
    std::lock_guard lock(mutex_);
    return marked_ && held_ && last_ == Said::locked ? say(Said::unlocked, now) : Step{};
  }
  // The display that could not be prepared after the unlock is tried once more, and until that is done it is as after the unlock: the client
  // asks for no size, and for its own again with the next word.
  Step retried(uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!marked_ || held_ || last_ != Said::displayFailed) return {};
    held_ = true; returning_ = left_ = false;
    return say(Said::unlocked, now);
  }
  // The worker is told to show the desktop, and answers that it does, from the next video on. A lock meanwhile, or a desktop
  // that did not come back yet (again), makes that answer one of before.
  void leaving() { std::lock_guard lock(mutex_); left_ = marked_ && held_; }
  void returned(bool ok) { std::lock_guard lock(mutex_); if (marked_ && held_ && left_) { returning_ = true; left_ = false; ok_ = ok; } }
  void again() { std::lock_guard lock(mutex_); returning_ = left_ = false; }
  bool returning() const { return returning_; }
  Step video(uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!returning_) return {};
    held_ = returning_ = false;
    return say(ok_ ? Said::ready : Said::displayFailed, now);
  }
  // A Broker that was away heard nothing meanwhile: the last word once more.
  Said last() const { std::lock_guard lock(mutex_); return last_; }

 private:
  Step say(Said said, uint64_t now) {
    if (said == last_) return {};
    const Step step{said, now - at_};
    last_ = said; at_ = now;
    return step;
  }
  mutable std::mutex mutex_;
  std::atomic<bool> marked_{false}, held_{false}, returning_{false};
  Said last_ = Said::none;
  uint64_t at_ = 0;
  bool ok_ = true, left_ = false;
};

// The display of a stream that was opened while Windows was locked. Any thread. It waits for the unlock, is prepared by the worker then, or
// could not be: the desktop is then shown as it is. none: every other stream, and that one once it has its display.
class LockedDisplay {
 public:
  enum class State : uint8_t { none, waits, preparing, asItIs };
  enum class Answer { other, done, again };
  // What this service does first after the unlock, as for a PC that somebody unlocked, is waited for this long; then the worker prepares the
  // display with what there is.
  static constexpr uint64_t waitMs = 30000;
  // And a display that could not be prepared is tried again for a size asked for this long after that at the earliest: the client asks for its
  // size by itself with the word of each failure.
  static constexpr uint64_t retryMs = 10000;
  void begin(bool locked) { std::lock_guard lock(mutex_); state_ = locked ? State::waits : State::none; told_ = false; since_ = 0; }
  State state() const { return state_; }
  bool told() const { return told_; }  // the worker prepares it now: no other command until it answers
  // Windows is locked again, or the capture gave way. The state that is over, and the next unlock begins anew; none: nothing changed
  // (what the worker was told goes on, and it answers what came of it).
  State lockedAgain() {
    std::lock_guard lock(mutex_);
    const State before = state_;
    if (told_) over_ = true;
    if (told_ || (before != State::preparing && before != State::asItIs)) return State::none;
    state_ = State::waits; since_ = 0;
    return before;
  }
  // The desktop is there, said again and again by the worker. free: nothing else is at work on the displays; verified: this service has done
  // its part. True, once: the worker may begin. waited: since the unlock.
  bool ready(bool free, bool verified, uint64_t now, uint64_t& waited) {
    std::lock_guard lock(mutex_);
    if (!since_) since_ = now;
    waited = now - since_;
    if (state_ != State::waits || !free || (!verified && waited < waitMs)) return false;
    state_ = State::preparing;
    return true;
  }
  // The worker is about to be told to show the desktop. True: and to prepare the display first. Nothing: not now, for it was locked again.
  std::optional<bool> leave() {
    std::lock_guard lock(mutex_);
    if (state_ == State::none) return false;
    if (state_ != State::preparing || told_) return std::nullopt;
    told_ = true; over_ = false;
    return true;
  }
  // Its answer. other: it was not about this; again: Windows was locked before it was done. So it is where that lock is over already and only
  // the display is missing: the worker shows the lock screen next, and with the desktop back the display is prepared anew. As it is, nothing
  // would ever be told to the worker again.
  Answer answered(bool ok, bool waits, uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!told_.exchange(false)) return Answer::other;
    waits = waits || (!ok && over_); since_ = 0; failed_ = now;
    state_ = waits ? State::waits : ok ? State::none : State::asItIs;
    return waits ? Answer::again : Answer::done;
  }
  // A size was asked for while the desktop is shown as it is. True: the worker is to be told once more.
  bool retry(uint64_t now) {
    std::lock_guard lock(mutex_);
    if (state_ != State::asItIs || now - failed_ < retryMs) return false;
    state_ = State::preparing;
    return true;
  }

 private:
  mutable std::mutex mutex_;
  std::atomic<State> state_{State::none};
  std::atomic<bool> told_{false};
  bool over_ = false;
  uint64_t since_ = 0, failed_ = 0;
};

// What Windows said of its sessions (WTS) since the last look, and how the console stands now. The stream goes on only
// through a lock and an unlock of its own session, with the same account signed in, at the same console. Everything
// else ends it as ever: a sign-out, another person, the console taken over by RDP, and whatever cannot be read.
struct ConsoleNow { uint32_t session = 0; bool console = false, known = false, locked = false; std::string sid; };
struct SessionChange { uint32_t type = 0, session = 0xffffffffu; };
inline constexpr uint32_t sessionLock = 7, sessionUnlock = 8;  // WTS_SESSION_LOCK, WTS_SESSION_UNLOCK
inline bool goesOn(uint32_t stream, const std::string& sid, const ConsoleNow& now, const std::vector<SessionChange>& changes) {
  if (!stream || stream == 0xffffffffu || sid.empty() || !now.known || !now.console || now.session != stream || now.sid != sid) return false;
  for (const auto& change : changes)
    if (change.type && (change.session == stream || change.session == 0xffffffffu) &&
        (change.session != stream || (change.type != sessionLock && change.type != sessionUnlock))) return false;
  return true;
}
// Locked after those changes: the last of them says it, which may be a moment ahead of what Windows answers.
inline bool lockedAfter(uint32_t stream, const ConsoleNow& now, const std::vector<SessionChange>& changes) {
  for (auto change = changes.rbegin(); change != changes.rend(); ++change)
    if (change->session == stream && (change->type == sessionLock || change->type == sessionUnlock)) return change->type == sessionLock;
  return now.locked;
}

// How a picture of one shape lies in another: as large as it fits, in the middle, bars beside it. Never stretched.
struct Fit { int x = 0, y = 0, width = 0, height = 0; };
inline Fit fit(int sourceWidth, int sourceHeight, int width, int height) {
  if (sourceWidth < 1 || sourceHeight < 1 || width < 1 || height < 1) return {};
  Fit to;
  if (int64_t(sourceWidth) * height >= int64_t(sourceHeight) * width) { to.width = width; to.height = std::clamp(int((int64_t(sourceHeight) * width + sourceWidth / 2) / sourceWidth), 1, height); }
  else { to.height = height; to.width = std::clamp(int((int64_t(sourceWidth) * height + sourceHeight / 2) / sourceHeight), 1, width); }
  to.x = (width - to.width) / 2; to.y = (height - to.height) / 2;
  return to;
}
// Where the whole picture, bars and all, would be on the desktop when that display lies in it so: a place in the picture is then the same
// place in this area, which may reach beyond the display.
struct Area { int left = 0, top = 0, right = 0, bottom = 0; bool operator==(const Area&) const = default; };
inline Area around(const Area& display, int width, int height) {
  const Fit in = fit(display.right - display.left, display.bottom - display.top, width, height);
  if (in.width < 2 || in.height < 2) return display;
  const auto side = [](int from, int to, int size, int at, int length, int& begin, int& end) {
    const double scale = double(to - from - 1) / (length - 1);
    begin = int(std::lround(from - at * scale)); end = begin + 1 + int(std::lround((size - 1) * scale));
  };
  Area out;
  side(display.left, display.right, width, in.x, in.width, out.left, out.right);
  side(display.top, display.bottom, height, in.y, in.height, out.top, out.bottom);
  return out;
}
// A place (0..1) in the whole picture as a place in what lies in it. On a bar: the nearest edge.
inline double within(double at, int size, int from, int length) {
  if (size < 2 || length < 2) return 0;
  return std::clamp((at * (size - 1) - from) / (length - 1), 0.0, 1.0);
}

// What a stream's capture thread shows: the desktop from its capture, Windows' lock screen, or the desktop as it is: its primary display,
// whatever that is, drawn into the picture the client has (the display could not be set to the size asked for).
enum class Show { desktop, lockScreen, asItIs };

// The start of a stream that is opened while Windows is locked: the command an ordinary start would have given the capture, with
// the size the desktop will have and no display named, for none is taken before the unlock.
inline Json openedLocked(const Json& source, const std::optional<StreamResize>& request, uint32_t width, uint32_t height) {
  Json out = source;
  if (request) {
    streamField(out, "requestId", request->requestId); streamField(out, "resizeId", request->resizeId); streamField(out, "epoch", double(request->epoch));
    std::get<Json::Object>(out.value).erase("initialViewport");
  }
  streamField(out, "captureLeft", 0.0); streamField(out, "captureTop", 0.0);
  streamField(out, "captureWidth", double(width)); streamField(out, "captureHeight", double(height));
  streamField(out, "displayDeviceName", std::string());
  Json display; display.value = Json::Object{};
  streamField(display, "left", 0.0); streamField(display, "top", 0.0); streamField(display, "right", double(width)); streamField(display, "bottom", double(height));
  streamField(display, "name", std::string()); streamField(display, "identity", std::string());
  Json displays; displays.value = Json::Array{std::move(display)};
  std::get<Json::Object>(out.value)["captureDisplays"] = std::move(displays);
  return out;
}
inline std::string startMessage(const std::string& source) { return std::string("{\"type\":\"") + workerStart + "\",\"sourceCommand\":" + source + '}'; }

// The helper's word about what it sees, in the section's header beside its heartbeat (ipc::FrameHeader note).
// keys, moves: what it did to bring the lock screen out from under the lock app.
// front: what was in front when it last tried: a window of the user's or one that could not be read, the lock app, no window, or the lock's own hidden one
// (explorer.exe's LockScreenControllerProxyWindow).
enum class Sight : uint32_t { lockScreen = 0, lockApp = 1, desktop = 2, leaving = 3, unknown = 4 };
enum class Front : uint32_t { other = 0, lockApp = 1, nothing = 2, lockShell = 3 };
inline constexpr uint32_t note(Sight sight, unsigned keys, unsigned moves, Front front = Front::other) noexcept { return uint32_t(sight) | std::min(keys, 255u) << 8 | std::min(moves, 255u) << 16 | uint32_t(front) << 24; }
inline constexpr Front frontOf(uint32_t note) noexcept { return Front(note >> 24); }
inline constexpr uint32_t stepsOf(uint32_t note) noexcept { return note >> 8 & 0xffffu; }  // keys | moves << 8
inline constexpr Sight sightOf(uint32_t note) noexcept { return Sight(note & 0xffu); }

// Windows' clock over a desktop that is NOT locked. A PC with modern standby lays it down about a second after its display goes off and locks
// only minutes later (DelayLockInterval, 900 s as Windows itself sets it there; run 53068470939 of win11-qa). A stream that begins in between
// would begin with the clock. So the display is woken and Ctrl pressed, which takes it away, as the mouse and Shift do not: the clock goes after
// half a second, and the user's window is in front again after 0.9 s (run 53071648631). Once more every clockMs, since a key may do no more than
// wake the display. Only while the clock itself is in front, which gets that key then: no window of the user's does, and the lock's own hidden
// window, which is in front for a moment as the clock goes, is waited out. It is looked first: where no clock lies, as on every PC with "Don't
// lock automatically" on (keep_unlocked.hpp: its DelayLockInterval is "never", and then no clock comes either), no key is pressed, and the mouse
// is moved only if the display is off. Windows gives no picture of a desktop whose display is off, and nothing in an ordinary start turns it on:
// the stream stood still, and Windows locked itself under it (run 53083240563). A lock app that slept as the display went off could not lay its
// clock down in the dark: then nothing at all is in front, and the clock comes as the display does, about 35 ms later. That is waited for.
struct ClockIo {
  std::function<Front()> front;
  std::function<bool()> dark;     // the display is off
  std::function<void()> wake, press;
  std::function<bool()> stopped;  // the stream ends, or Windows is locked now
  std::function<uint64_t()> nowMs;
  std::function<void(uint32_t)> wait;
};
struct ClockTaken { unsigned keys = 0; bool there = false, gone = true, lit = false; };
inline constexpr uint64_t clockMs = 1000, clockLimitMs = 4000, litMs = 1500;
inline ClockTaken takeClockAway(const ClockIo& io) {
  ClockTaken out;
  const auto clock = [](Front front) { return front == Front::lockApp || front == Front::lockShell; };
  if (io.stopped()) return out;
  const uint64_t began = io.nowMs();
  Front first = io.front();
  if (!clock(first)) {
    if (!io.dark()) return out;
    io.wake(); out.lit = true;
    while (first == Front::nothing && !io.stopped() && io.nowMs() - began < litMs) { io.wait(20); first = io.front(); }
    if (!clock(first)) return out;
  } else {
    io.wake();
  }
  for (uint64_t pressed = 0;;) {
    const Front front = io.front();
    out.gone = !clock(front);
    out.there = true;
    const uint64_t now = io.nowMs();
    if (out.gone || io.stopped() || now - began >= clockLimitMs) return out;
    if (front == Front::lockApp && (!out.keys || now - pressed >= clockMs)) { io.press(); ++out.keys; pressed = now; }
    io.wait(20);
  }
}

// The worker's lock loop: what it shows now, and when it asks the service for a helper. A helper that does not come, ends
// or shows nothing is asked for again for as long as Windows is locked; meanwhile a plain notice stands in.
class LockFeed {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto noticeAfter = std::chrono::milliseconds(1500);  // without a picture of the lock screen
  static constexpr auto answerWithin = std::chrono::milliseconds(4000), aliveWithin = std::chrono::milliseconds(3000);
  static constexpr auto retryAfter = std::chrono::milliseconds(5000);   // the service starts twelve a minute at most
  struct Tick {
    uint32_t request = 0;    // ask the service for a helper, with this number
    bool first = false;      // its first picture is here: the client's input may go to it
    bool drop = false;       // that helper is done with
    bool fresh = false;      // frame() is another picture than in the last tick
    bool notice = false;     // the notice is what the stream shows; otherwise frame(), when there is one
    bool turned = false;     // the picture changed between the two: a key frame, so that nothing is blended
    std::array<uint32_t, 4> records{}; unsigned recordCount = 0;
  };
  LockFeed(uint32_t number, Clock::time_point now) : number_(number), began_(now), ask_(now), shown_(now) {}

  // The service's answers.
  void attach(std::shared_ptr<const uint8_t> view, uint32_t width, uint32_t height, uint32_t number, Clock::time_point now) {
    if (phase_ != Phase::asked || number != number_) return;
    held_ = std::move(view); reader_ = secure::ipc::Reader{held_.get(), width, height, 0};
    phase_ = Phase::attached; began_helper_ = alive_ = now; beat_ = reader_.alive(); first_ = true;
  }
  void denied(uint32_t number, Clock::time_point now) { if (phase_ == Phase::asked && number == number_) { failed_ = true; end(now); } }

  // wanted: a helper is needed (Windows is locked, or a UAC prompt stands where the desktop should be). Otherwise the last
  // picture stays until the desktop's.
  Tick tick(Clock::time_point now, bool wanted) {
    Tick out;
    const auto record = [&](Record what, uint64_t value) { if (out.recordCount < out.records.size()) out.records[out.recordCount++] = lockstream::record(what, value); };
    if (std::exchange(failed_, false)) record(Record::helperFailed, 0);
    if (phase_ == Phase::asked && now - asked_ >= answerWithin) { record(Record::helperFailed, 1); end(now); out.drop = true; }
    if (phase_ == Phase::attached) {
      if (const uint32_t beat = reader_.alive(); beat != beat_) { beat_ = beat; alive_ = now; }
      const auto state = reader_.state();
      const auto sight = sightOf(reader_.note());
      if (reader_.read(bgra_, scratch_)) {
        width_ = reader_.width; height_ = reader_.height;
        out.fresh = have_ = true;
        if (std::exchange(first_, false)) { out.first = true; if (!std::exchange(seen_, true)) record(Record::picture, ms(now - began_)); }
      }
      const bool beneath = sight == Sight::lockApp || sight == Sight::desktop;
      if (beneath && !covered_) { covered_ = true; record(Record::covered, uint32_t(frontOf(reader_.note()))); }
      if (!beneath && covered_ && sight != Sight::unknown) { covered_ = false; record(Record::lifted, stepsOf(reader_.note())); }
      // It shows the lock screen as it is now: a still one brings no new picture, only the heartbeat.
      if (have_ && !first_ && state == secure::ipc::stateRunning && now - alive_ < noticeAfter && (sight == Sight::lockScreen || sight == Sight::leaving)) shown_ = now;
      if (state != secure::ipc::stateRunning || now - alive_ >= aliveWithin) {
        // After the unlock it goes by itself (stateEnded): nothing was lost, and another lock asks for the next at once.
        const bool ended = state == secure::ipc::stateEnded;
        if (wanted && !ended) record(Record::helperLost, state);
        end(now, ended); out.drop = true;
      }
    }
    if (phase_ == Phase::none && wanted && now >= ask_) { phase_ = Phase::asked; asked_ = now; out.request = ++number_; covered_ = false; }
    const bool notice = (!have_ && now - shown_ >= noticeAfter) || (have_ && wanted && now - shown_ >= noticeAfter);
    if (notice != notice_) { notice_ = notice; out.turned = true; if (notice) record(Record::notice, ms(now - began_)); else out.fresh = true; }
    out.notice = notice_;
    return out;
  }
  bool has() const { return have_; }
  const std::vector<uint8_t>& frame() const { return bgra_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t number() const { return number_; }
  bool attached() const { return phase_ == Phase::attached; }
  secure::ipc::InputCounts inputs() const { return phase_ == Phase::attached ? reader_.inputCounts() : secure::ipc::InputCounts{}; }

 private:
  enum class Phase { none, asked, attached };
  static uint64_t ms(Clock::duration value) { return uint64_t(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(value).count())); }
  void end(Clock::time_point now, bool orderly = false) {
    // One that showed something for a while is replaced at once.
    const bool good = orderly || (phase_ == Phase::attached && !first_ && now - began_helper_ >= retryAfter);
    phase_ = Phase::none; ask_ = good ? now : now + retryAfter; reader_ = {}; held_.reset();
  }
  Phase phase_ = Phase::none;
  uint32_t number_, beat_ = 0, width_ = 0, height_ = 0;
  Clock::time_point began_, ask_, shown_, asked_{}, alive_{}, began_helper_{};
  std::shared_ptr<const uint8_t> held_;
  secure::ipc::Reader reader_;
  std::vector<uint8_t> bgra_, scratch_;
  bool have_ = false, first_ = false, seen_ = false, covered_ = false, notice_ = false, failed_ = false;
};

// The worker's look at Windows while its lock loop runs: unlocked, with its own desktop back, and that for a moment. The
// two come in either order, and at a lock the flag may still say "unlocked" when everything else knows.
class DesktopBack {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr auto settled = std::chrono::milliseconds(150), again = std::chrono::milliseconds(700);
  // from: nothing is said before it (a capture that could not begin after the unlock waits a little).
  explicit DesktopBack(Clock::time_point from) : from_(from) {}
  // True: say so now. Said again while nothing comes of it.
  bool look(bool unlocked, bool desktop, Clock::time_point now) {
    if (!unlocked || !desktop) { since_.reset(); return false; }
    if (!since_) since_ = now;
    if (now < from_ || now - *since_ < settled || (said_ && now - *said_ < again)) return false;
    said_ = now;
    return true;
  }
  bool there() const { return since_.has_value(); }

 private:
  Clock::time_point from_;
  std::optional<Clock::time_point> since_, said_;
};

}  // namespace host::lockstream
