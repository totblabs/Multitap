#pragma once
// lock-console-v1: the control loop of the SYSTEM helper that shows the lock screen of a machine without a console of
// its own, and takes keys and the pointer for it. The Windows service launches it on winsta0\Winlogon
// (lock_console_service.hpp) for a Console the broker let the desktop's own account open, as it opens Proxmox's
// console of a VM. Windows' lock is not passed by: whoever is there presses "sign in" or types the password.
//
// What it may see and touch is checked afresh on every tick and before every single input:
//   * this process is SYSTEM, on WinSta0, in the session it was started for, and that session is the console's;
//   * the session is LOCKED, with the same account signed in as when it began;
//   * Winlogon's desktop has the input, and this thread is on it. Where Windows' lock app lies over the lock screen (the
//     clock, a window on the user's own desktop) one key takes it away first, as a person would: Io::lift.
// The moment Windows is unlocked it lets go of what it holds and ends: the user's desktop is the stream's.
//
// Windows, the clock and the pipes are given through Io, so this loop is pure and the tests drive it with fakes.
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lock_console_rfb.hpp"

namespace host::lockconsole {

struct Config { uint32_t session = 0; std::string sid; };
enum class Session { unknown, locked, unlocked, nobody };
struct Seen {
  // The session: observed now, never remembered.
  uint32_t session = 0;
  Session state = Session::unknown;
  std::string sid;
  // This process.
  bool system = false, winSta0 = false, threadWinlogon = false, inputWinlogon = false;
  uint32_t ownSession = 0;
  bool inputDefault = false;  // the user's own desktop has the input
};
// The process's exit code is 64 + this.
enum class End : uint32_t {
  closed = 0,     // the service closed the pipe, or the picture could not be handed over
  unlocked = 1,   // the ordinary end: Windows is unlocked
  scope = 2,      // signed out, another session or account, or no longer this desktop
  protocol = 3,   // not RFB as it is spoken here
  picture = 4,    // Windows gave no picture of the lock screen
  badConfig = 5
};
// With liftedBit when a key was pressed for the lock app, and coveredBit when the user's desktop had the input of the locked session.
inline constexpr uint32_t exitBase = 64, liftedBit = 16, coveredBit = 32;
struct Exit { std::optional<End> end; uint32_t bare = 0; bool lifted = false, covered = false; };
inline Exit exitOf(uint32_t code) {
  const uint32_t rest = code - exitBase, end = rest & 15;
  if (code < exitBase || rest >= 64 || end > uint32_t(End::badConfig)) return {{}, code};
  return {End(end), 0, (rest & liftedBit) != 0, (rest & coveredBit) != 0};
}

enum class Scope { allowed, wait, covered, unlocked, lost };
inline Scope scopeOf(const Config& config, const Seen& seen) {
  if (!seen.system || !seen.winSta0 || seen.ownSession != config.session) return Scope::lost;
  // Between two states Windows says nothing sure: no picture and no input meanwhile, for a short time.
  if (seen.session != config.session || seen.state == Session::unknown) return Scope::wait;
  if (seen.state == Session::nobody || seen.sid != config.sid) return Scope::lost;
  if (seen.state == Session::unlocked) return Scope::unlocked;
  return seen.inputWinlogon && seen.threadWinlogon ? Scope::allowed : seen.inputDefault ? Scope::covered : Scope::wait;
}

struct Io {
  std::function<Seen()> look;
  std::function<uint64_t()> nowMs;
  std::function<bool(unsigned)> lift;                   // one key for the lock app, after so many before it; false: it is not what lies there
  std::function<bool(Picture&)> capture;                // the lock screen as it is now
  std::function<const Shape*()> shape;                  // the pointer's shape, or null
  std::function<uint8_t()> lights;                      // bit 0 Scroll, 1 Num, 2 Caps Lock
  std::function<std::vector<uint8_t>()> read;           // what has come since the last call
  std::function<bool()> sent;                           // the last send has left
  std::function<bool(std::vector<uint8_t>)> send;
  std::function<void(const Pointer&, uint32_t width, uint32_t height)> pointer;  // a place in a picture of that size
  std::function<void(const Key&)> key;
  std::function<void()> release;                        // let go of every key and button still held, wherever the input is now
  std::function<bool()> closed;
  std::function<void(uint32_t ms)> wait;                // ends early when something has come
};

// settledMs: at the unlock the user's desktop gets its input back a moment before Windows says that the lock is gone. A key
// for the lock app waits until that moment is surely over.
inline constexpr uint64_t waitScopeMs = 3000, settledMs = 500, liftMs = 700, coveredMs = 12000, firstPictureMs = 8000, frameMs = 60, tickMs = 15;
inline constexpr size_t maximumHeld = 1024 * 1024;

inline End run(const Config& config, const Io& io) {
  if (!config.session || config.session == 0xffffffffu || config.sid.empty() || !io.look || !io.nowMs || !io.lift || !io.capture ||
      !io.shape || !io.lights || !io.read || !io.sent || !io.send || !io.pointer || !io.key || !io.release || !io.closed || !io.wait)
    return End::badConfig;
  struct Release { const Io& io; ~Release() { io.release(); } } release{io};
  std::optional<End> over;
  // Every input asks again: the lock may have gone between two keys of one message.
  const auto allowed = [&] {
    if (over) return false;
    switch (scopeOf(config, io.look())) {
      case Scope::allowed: return true;
      case Scope::unlocked: over = End::unlocked; return false;
      case Scope::lost: over = End::scope; return false;
      default: return false;
    }
  };
  Picture picture;
  RfbServer rfb({[&](const Pointer& at) { if (allowed()) io.pointer(at, picture.width, picture.height); },
                 [&](const Key& key) { if (allowed()) io.key(key); }});
  uint64_t began = 0, waiting = 0, covered = 0, lifting = 0, last = 0;
  bool begun = false;
  unsigned lifts = 0;  // since the lock screen was last seen
  std::vector<uint8_t> held;  // what came and was not looked at yet: read at once, or the wait below ends at once each time
  while (!over) {
    if (io.closed()) return End::closed;
    if (const auto bytes = io.read(); !bytes.empty()) {
      if (held.size() + bytes.size() > maximumHeld) return End::protocol;
      held.insert(held.end(), bytes.begin(), bytes.end());
    }
    const Seen seen = io.look();
    const Scope scope = scopeOf(config, seen);
    const uint64_t now = io.nowMs();
    if (scope == Scope::unlocked) return End::unlocked;
    if (scope == Scope::lost) return End::scope;
    if (scope == Scope::wait || scope == Scope::covered) {
      if (!waiting) waiting = now + 1;
      if (scope == Scope::wait) covered = 0;
      else if (!covered) covered = now + 1;
      if (covered && now + 1 - covered >= settledMs && now >= lifting) { lifting = now + liftMs; if (io.lift(lifts)) ++lifts; }
      // Still locked with the same account, and its lock screen does not come: no picture, and nobody signed out.
      if (now + 1 - waiting >= (lifts ? coveredMs : waitScopeMs)) return seen.session == config.session && seen.state == Session::locked ? End::picture : End::scope;
      io.wait(uint32_t(tickMs));
      continue;
    }
    waiting = covered = 0; lifts = 0;
    if (!begun) {
      if (!began) began = now;
      if (io.capture(picture) && picture.valid()) { begun = true; rfb.begin(picture.width, picture.height); }
      else {
        if (now - began >= firstPictureMs) return End::picture;
        io.wait(100);
        continue;
      }
    }
    if (const auto bytes = std::exchange(held, {}); !bytes.empty() && !rfb.receive(bytes.data(), bytes.size())) return over.value_or(End::protocol);
    if (over) break;
    if (io.sent()) {
      if (auto answers = rfb.take(); !answers.empty()) {
        if (!io.send(std::move(answers))) return End::closed;
      } else if (rfb.wants() && now - last >= frameMs) {
        last = now;
        // A picture that Windows does not give now (it changes the screen) is asked for again.
        if (io.capture(picture) && picture.valid()) {
          bool refused = false;
          auto update = rfb.update(picture, io.shape(), io.lights(), refused);
          if (refused) return End::protocol;
          if (!update.empty() && !io.send(std::move(update))) return End::closed;
        }
      }
    }
    io.wait(uint32_t(tickMs));
  }
  return *over;
}

// The service's command line for the helper.
struct Command { uint32_t session = 0; std::string sid; uint64_t in = 0, out = 0; };
inline std::optional<Command> parseCommand(int argc, const wchar_t* const* argv) {
  Command command;
  const auto number = [](const std::wstring& text, uint64_t most) -> uint64_t {
    if (text.empty() || text.size() > 10 || text.find_first_not_of(L"0123456789") != std::wstring::npos) return 0;
    const uint64_t value = std::stoull(text);
    return value <= most ? value : 0;
  };
  if (argc != 10) return {};
  for (int i = 2; i + 1 < argc; i += 2) {
    const std::wstring key = argv[i], value = argv[i + 1];
    if (key == L"--session" && !command.session) command.session = uint32_t(number(value, 0xfffffffeu));
    else if (key == L"--sid" && command.sid.empty()) {
      if (value.size() < 8 || value.size() > 184 || value.rfind(L"S-1-", 0) != 0 || value.find_first_not_of(L"S-0123456789") != std::wstring::npos) return {};
      for (const wchar_t c : value) command.sid.push_back(char(c));  // S, - and digits only (checked above)
    } else if (key == L"--in" && !command.in) command.in = number(value, 0xffffffffu);
    else if (key == L"--out" && !command.out) command.out = number(value, 0xffffffffu);
    else return {};
  }
  if (!command.session || command.sid.empty() || command.in < 4 || command.out < 4 || command.in == command.out) return {};
  return command;
}

// Which key a character of the page stands for. Letters, digits and signs go as the character itself, whatever the
// keyboard of the desktop is; the rest by their virtual key.
struct Named { uint16_t virtualKey = 0; bool extended = false; char32_t text = 0; };
inline std::optional<Named> named(uint32_t keysym) {
  if ((keysym >= 0x20 && keysym <= 0x7e) || (keysym >= 0xa0 && keysym <= 0xff)) return Named{0, false, char32_t(keysym)};
  if (keysym > 0x01000000 && keysym <= 0x0110ffff) {
    const char32_t text = char32_t(keysym - 0x01000000);
    if (text < 0x20 || (text >= 0xd800 && text <= 0xdfff)) return {};
    return Named{0, false, text};
  }
  if (keysym >= 0xffb0 && keysym <= 0xffb9) return Named{0, false, char32_t(U'0' + keysym - 0xffb0)};  // the keypad's digits
  if (keysym >= 0xffbe && keysym <= 0xffc9) return Named{uint16_t(0x70 + keysym - 0xffbe), false, 0};  // F1 to F12
  switch (keysym) {
    case 0xff08: return Named{0x08, false, 0};  // Backspace
    case 0xff09: case 0xfe20: return Named{0x09, false, 0};  // Tab
    case 0xff0d: return Named{0x0d, false, 0};  // Enter
    case 0xff8d: return Named{0x0d, true, 0};   // the keypad's Enter
    case 0xff1b: return Named{0x1b, false, 0};  // Esc
    case 0xff50: return Named{0x24, true, 0};   // Home
    case 0xff51: return Named{0x25, true, 0};   // Left
    case 0xff52: return Named{0x26, true, 0};   // Up
    case 0xff53: return Named{0x27, true, 0};   // Right
    case 0xff54: return Named{0x28, true, 0};   // Down
    case 0xff55: return Named{0x21, true, 0};   // Page Up
    case 0xff56: return Named{0x22, true, 0};   // Page Down
    case 0xff57: return Named{0x23, true, 0};   // End
    case 0xff63: return Named{0x2d, true, 0};   // Insert
    case 0xffff: return Named{0x2e, true, 0};   // Delete
    case 0xffe1: return Named{0xa0, false, 0};  // Shift
    case 0xffe2: return Named{0xa1, false, 0};
    case 0xffe3: return Named{0xa2, false, 0};  // Ctrl
    case 0xffe4: return Named{0xa3, true, 0};
    case 0xffe9: return Named{0xa4, false, 0};  // Alt
    case 0xffea: return Named{0xa5, true, 0};
    case 0xffe5: return Named{0x14, false, 0};  // Caps Lock
    default: return {};
  }
}

}  // namespace host::lockconsole
