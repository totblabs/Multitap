#pragma once
// lock-stream-v1: the control loop of the SYSTEM helper that shows Windows' lock screen in a stream and takes the
// client's input for it. The service launches it on winsta0\Winlogon for a marked stream of a locked session
// (secure_desktop_launch.hpp). It is no Role::secure helper: that one shows a UAC prompt of an UNLOCKED session and keeps
// its own rule (secure_desktop_scope.hpp helperAllowed) as it is. This one is for the lock alone:
//   * this process is SYSTEM, on WinSta0, in the session it was started for, and that session is the console's;
//   * the same account is signed in there as the stream's, and the session is LOCKED by Windows' own word;
//   * Winlogon's desktop has the input, and this thread is on it.
// That is looked at afresh on every tick, before every picture and before every single input. Nothing else of a locked
// session is shown or touched: where the user's own desktop has the input (Windows' lock app, the clock, is a window there and
// lies over the lock screen) no picture of it is taken and no input of the client reaches it; the lock screen is brought out
// from under it as a person would do it, with a key (HelperIo::lift). After the unlock the lock screen leaves on its own; its last pictures are
// shown, nothing is typed any more, and the helper goes when the user's desktop has the input.
//
// Windows, the clock and the pipes come through HelperIo, so this loop is pure and the tests drive it with fakes.
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json_object.hpp"
#include "lock_stream.hpp"
#include "secure_desktop_helper.hpp"  // InputNote, PenAsMouse
#include "secure_desktop_scope.hpp"   // inputEventAllowed
#include "touch_input.hpp"            // touchInputFrame

namespace host::lockstream {

enum class Session { unknown, locked, unlocked, nobody };
// Observed now, never remembered.
struct Seen {
  uint32_t session = 0;                 // the console's
  Session state = Session::unknown;
  std::string sid;                      // who is signed in there
  // This process.
  bool system = false, winSta0 = false, threadWinlogon = false, inputWinlogon = false;
  uint32_t ownSession = 0;
  bool inputDefault = false;            // the user's own desktop has the input
};
struct HelperConfig {
  uint32_t session = 0;
  std::string sid;                      // the stream's user, never a service
  uint32_t width = 0, height = 0;       // the stream's picture
};
enum class Scope {
  lockScreen,  // shown, and it takes the input
  covered,     // locked, and the user's desktop has the input: neither shown nor touched
  leaving,     // unlocked, and Winlogon's desktop still shows: its picture, no input
  opened,      // unlocked, and the user's desktop is back: this helper's ordinary end
  wait,        // between two states Windows says nothing sure: nothing meanwhile
  lost         // signed out, another session or account, or not this desktop's process
};
inline Scope scopeOf(const HelperConfig& config, const Seen& seen) {
  if (!seen.system || !seen.winSta0 || seen.ownSession != config.session) return Scope::lost;
  if (seen.session != config.session || seen.state == Session::unknown) return Scope::wait;
  if (seen.state == Session::nobody || seen.sid != config.sid) return Scope::lost;
  const bool winlogon = seen.inputWinlogon && seen.threadWinlogon;
  if (seen.state == Session::unlocked) return winlogon ? Scope::leaving : seen.inputDefault ? Scope::opened : Scope::wait;
  return winlogon ? Scope::lockScreen : seen.inputDefault ? Scope::covered : Scope::wait;
}

// One step to bring the lock screen out: what was in front of it, and what was done. That the session is locked and the user's desktop has the
// input is reason enough for the key: Windows' lock app need not be in front. Where Windows itself locks some minutes after the display went
// off, the lock's own hidden window is, and the app lies suspended under it (a PC with modern standby, run 53068470939 of win11-qa). There the
// first key only wakes the display and brings the clock, and the next one, liftMs later, takes it away. Only where a window of the user's seems
// to be in front the mouse is moved first, which wakes the display and may bring the app.
struct Lifted { Front front = Front::other; bool moved = false, pressed = false; };
inline bool keyMay(Front front, unsigned before) noexcept { return front != Front::other || before > 0; }

enum class HelperExit {
  opened,           // the ordinary end
  scopeLost,        // see Scope::lost, or nothing sure for waitMs
  transportClosed,  // the service closed the pipe, the worker exited, or the picture could not be handed over
  badConfig
};

struct HelperIo {
  std::function<Seen()> look;
  std::function<uint64_t()> nowMs;
  std::function<Lifted(unsigned)> lift;                    // one step for a covered lock screen, after so many before it
  std::function<bool(std::vector<uint8_t>&)> capture;      // the lock screen in a picture of width x height, BGRA, with its pointer
  std::function<bool(const std::vector<uint8_t>&)> frame;  // hand it over; false: stop
  std::function<void(uint32_t)> alive;                     // the heartbeat, with note()
  std::function<std::optional<Json>()> nextInput;
  std::function<bool(const Json&)> inject;                 // an input whose place, if it has one, is a place in the picture
  std::function<void()> release;                           // let go of every key and button still held, wherever the input is now
  std::function<bool()> stopped;
  std::function<void(secure::InputNote)> note;             // counts only
  std::function<void(uint32_t)> wait;                      // milliseconds
};

// settledMs: at the unlock the user's desktop has the input a moment before Windows says that the lock is gone, so a key for the
// lock app waits until that moment is surely over. busyMs: how long after an input or a change the picture is taken often.
inline constexpr uint64_t settledMs = 500, liftMs = 700, restMs = 5000, waitMs = 15000, leavingMs = 5000, busyMs = 1500, fastMs = 33, slowMs = 120;
inline constexpr uint32_t tickMs = 12;

// A finger on the lock screen, as the mouse it stands for: no touch is injected there. The first finger down is the left button from
// where it touched to where it is lifted, which taps what it taps and drags what it drags; the others say nothing. One that is given up lets go in the corner of the
// picture, where nothing is pressed (as secure::PenAsMouse).
class TouchAsMouse {
 public:
  std::vector<Json> events(const Json& touch) {
    std::vector<Json> said;
    const auto frame = touchInputFrame(touch);
    if (!frame) return said;
    for (const auto& contact : *frame) {
      if (contact.phase == TouchPhase::down) {
        if (finger_ && *finger_ != contact.id) continue;
        // Down again: the lift between was lost.
        if (finger_) said.push_back(button(false, contact.x, contact.y));
        finger_ = contact.id;
        said.push_back(move(contact.x, contact.y));
        said.push_back(button(true, contact.x, contact.y));
      } else if (!finger_ || *finger_ != contact.id) {
        continue;
      } else if (contact.phase == TouchPhase::move) {
        said.push_back(move(contact.x, contact.y));
      } else if (contact.phase == TouchPhase::up) {
        said.push_back(button(false, contact.x, contact.y));
        finger_.reset();
      } else {
        said.push_back(move(0, 0));
        said.push_back(button(false, 0, 0));
        finger_.reset();
      }
    }
    return said;
  }
  void reset() { finger_.reset(); }

 private:
  static Json input(const char* event, double x, double y) {
    Json::Object fields;
    fields["type"] = Json{std::string("input")};
    fields["event"] = Json{std::string(event)};
    fields["x"] = Json{x};
    fields["y"] = Json{y};
    return Json{std::move(fields)};
  }
  static Json move(double x, double y) { return input("move", x, y); }
  static Json button(bool down, double x, double y) {
    Json said = input("button", x, y);
    auto& fields = std::get<Json::Object>(said.value);
    fields["button"] = Json{std::string("left")};
    fields["down"] = Json{down};
    return said;
  }
  std::optional<uint32_t> finger_;
};

// An input's place in the stream's picture as one on the display that lies in it (lock_stream.hpp fit).
inline Json onDisplay(Json event, const Fit& fit, int width, int height) {
  auto* fields = std::get_if<Json::Object>(&event.value);
  if (!fields) return event;
  const auto place = [&](const char* key, int size, int from, int length) {
    const auto found = fields->find(key);
    if (found == fields->end()) return;
    if (const auto* at = std::get_if<double>(&found->second.value); at && *at >= 0 && *at <= 1) found->second = Json{within(*at, size, from, length)};
  };
  place("x", width, fit.x, fit.width);
  place("y", height, fit.y, fit.height);
  return event;
}

inline HelperExit runHelper(const HelperConfig& config, const HelperIo& io) {
  if (!config.session || config.session == 0xffffffffu || config.sid.empty() || !config.width || !config.height || !io.look || !io.nowMs || !io.lift ||
      !io.capture || !io.frame || !io.alive || !io.nextInput || !io.inject || !io.release || !io.stopped || !io.wait)
    return HelperExit::badConfig;
  struct Release { const HelperIo& io; ~Release() { io.release(); } } release{io};
  using secure::InputNote;
  const auto note = [&](InputNote what) { if (io.note) io.note(what); };
  secure::PenAsMouse pen(config.width, config.height);
  TouchAsMouse touch;
  std::vector<uint8_t> picture, sent;
  std::optional<Scope> before;
  uint64_t since = 0, lifting = 0, captured = 0, busy = 0;
  unsigned keys = 0, moves = 0, lifts = 0;  // since this helper began; lifts: since the lock screen was last seen
  Front front = Front::other;  // at the last step
  bool asked = false;
  // Nothing takes what comes now. A press there says that the person wants the lock screen.
  const auto drain = [&] {
    for (int count = 0; count < 64; ++count) {
      const auto event = io.nextInput();
      if (!event) return;
      note(InputNote::received); note(InputNote::dropped);
      const auto kind = event->get("event").string();
      if (kind == "key" || kind == "button" || kind == "touch" || kind == "text") asked = true;
    }
  };
  for (;;) {
    if (io.stopped()) return HelperExit::transportClosed;
    const Scope scope = scopeOf(config, io.look());
    const uint64_t now = io.nowMs();
    if (!before || *before != scope) {
      // What is still down is let go of wherever the input went, and a stroke does not go on there.
      if (before && *before == Scope::lockScreen) { pen.reset(); touch.reset(); io.release(); }
      before = scope; since = now; asked = false;
      if (scope == Scope::lockScreen) { lifts = 0; busy = now; }
    }
    if (scope == Scope::opened) return HelperExit::opened;
    if (scope == Scope::lost) return HelperExit::scopeLost;
    if (scope == Scope::wait) {
      io.alive(lockstream::note(Sight::unknown, keys, moves));
      if (now - since >= waitMs) return HelperExit::scopeLost;
      drain(); io.wait(tickMs * 2);
      continue;
    }
    if (scope == Scope::covered) {
      if (now - since >= settledMs && (now >= lifting || asked)) {
        asked = false; lifting = now + (lifts < 10 ? liftMs : restMs);
        const auto done = io.lift(lifts);
        front = done.front; keys += done.pressed; moves += done.moved; lifts += done.pressed || done.moved;
      }
      io.alive(lockstream::note(now - since < settledMs ? Sight::unknown : front == Front::lockApp ? Sight::lockApp : Sight::desktop, keys, moves, front));
      drain(); io.wait(tickMs * 2);
      continue;
    }
    const bool leaving = scope == Scope::leaving;
    // A prompt that came right after the unlock is the worker's to show, not this helper's.
    if (leaving && now - since >= leavingMs) return HelperExit::opened;
    io.alive(lockstream::note(leaving ? Sight::leaving : Sight::lockScreen, keys, moves));
    if (leaving) drain();
    else for (int count = 0; count < 64; ++count) {
      const auto event = io.nextInput();
      if (!event) break;
      note(InputNote::received);
      const auto type = event->get("type").string();
      if (!secure::inputTypeAllowed(type)) { note(InputNote::dropped); continue; }
      if (type == "input.reset") { pen.reset(); touch.reset(); io.release(); continue; }
      const auto kind = event->get("event").string();
      std::vector<Json> said;
      if (kind == "pen") said = pen.events(*event); else if (kind == "touch") said = touch.events(*event); else said.push_back(*event);
      if (said.empty()) { note(InputNote::dropped); continue; }
      for (const auto& one : said) {
        // Each asks again: the lock may have gone between two keys.
        if (!secure::inputEventAllowed(one.get("event").string()) || scopeOf(config, io.look()) != Scope::lockScreen) { note(InputNote::dropped); continue; }
        busy = io.nowMs();
        note(io.inject(one) ? InputNote::injected : InputNote::refused);
      }
    }
    if (const uint64_t at = io.nowMs(); at - captured >= (leaving || at - busy < busyMs ? fastMs : slowMs)) {
      captured = at;
      // The place it was taken from is looked at again before it goes out.
      if (io.capture(picture) && picture.size() == size_t(config.width) * config.height * 4 && picture != sent) {
        const Scope still = scopeOf(config, io.look());
        if (still == Scope::lockScreen || still == Scope::leaving) {
          if (!io.frame(picture)) return HelperExit::transportClosed;
          std::swap(sent, picture); busy = io.nowMs();
        }
      }
    }
    io.wait(tickMs);
  }
}

}  // namespace host::lockstream
