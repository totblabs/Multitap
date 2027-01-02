#pragma once
// pointer-hold-v1 (docs/remote-session-protocol.md): the pointer of a client that holds the mouse (마우스 잠금).
//
// The client shows its own PC's cursor, held inside the picture, and sends the place it is at, so what the user sees
// never waits for the network. Here that place becomes the movement of ONE ordinary USB mouse, the Host's own
// (pointer_device.hpp): some games take a mouse and nothing a program injects. A mouse knows movement only, so after
// each report this looks where Windows really put the pointer and sends what is missing as the next one (0.2 to
// 0.4 ms a report through the usbip-win2 controller, measured 2026-12-28 on Windows Server 2022 and 2025). A button
// goes down when the pointer has come to its place. Where the mouse is not there, or Windows has not taken it up yet (it drops
// what such a mouse says), a place is injected as in any other session. So it is until the mouse has answered: it is asked with
// a few counts first, and nothing of the client's goes to it before. From then on it carries everything: some games drop what a
// program injects without a word, so that is no way out as long as the mouse is there and has moved the pointer.
//
// A report can be late: the controller's driver takes it on a thread of ordinary priority, so on a PC whose processor is
// busy with other programs that takes a time slice or several (15 to 200 ms, measured the same day). It still comes, in its
// order, so nothing is ever sent twice, and whether it has come is not guessed: Windows keeps a history of the pointer, and
// every report with movement is in there (Trail). A button does not wait for such a turn: it goes right behind the movement,
// with what is still missing in its own report. As long as any of them come, however late, all of them are waited for. Where that
// history says nothing, or nothing new although the pointer goes where it was sent, the pointer's place tells instead.
//
// Where an application hides the cursor, keeps it on a spot or puts it back after every movement, there is no place to
// go to: movement stays movement, and the client is told (Told) so that it sends what its mouse does instead. The same where it
// has a pointer of its own, which it moves by what the mouse says and at its own speed, and puts Windows' pointer there: that is
// seen by the pointer leaving its places again and again, and lasts as long as this window is in front, or until the pointer
// goes just as far as Windows moves it. And the same where the pointer does not follow the hand for half a second, whatever holds it.
//
// Standard C++ only; Windows is handed in (HeldPointer::Os), so the tests run all of it against a model of Windows'
// pointer (held_pointer_test.cpp).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace host::held {

struct Spot {
  int32_t x = 0, y = 0;
  friend bool operator==(const Spot&, const Spot&) = default;
};
// Where Windows lets the pointer be; right and bottom are the first pixels outside.
struct Room {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
  friend bool operator==(const Room&, const Room&) = default;
  bool valid() const { return right > left && bottom > top; }
  Spot inside(const Spot& p) const { return {std::clamp(p.x, left, right - 1), std::clamp(p.y, top, bottom - 1)}; }
};
// Windows' pointer options: "Enhance pointer precision", the speed (1..20, SPI_GETMOUSESPEED), and what precision
// goes by: the curve of the registry (SmoothMouseXCurve, SmoothMouseYCurve) and the display's dots per inch.
struct Settings {
  bool enhanced = true;
  int speed = 10;
  double dpi = 96;
  std::array<double, 5> curveX{0, 0.430008, 1.25, 3.86, 40}, curveY{0, 1.07027, 4.14062, 18.9844, 443.75};
  friend bool operator==(const Settings&, const Settings&) = default;
};
// One report of the mouse. Buttons: 1 left, 2 right, 4 middle, 8 back, 16 forward. whole: it goes out as it is, however late,
// for the pointer's place is counted on it, or it is a click; without that the mouse may join movement and leave out what is
// too old. alone: the mouse has been given up, and nothing that still waits there before this report happens any more.
struct Report {
  uint8_t buttons = 0;
  int32_t dx = 0, dy = 0, wheel = 0, pan = 0;
  bool whole = false, alone = false;
  friend bool operator==(const Report&, const Report&) = default;
};
inline constexpr int32_t reportReach = 32767, reportWheel = 127;
// The bytes of usb_virtual_mouse.hpp.
inline std::array<uint8_t, 7> reportBytes(const Report& r) {
  const auto x = uint16_t(int16_t(std::clamp(r.dx, -reportReach, reportReach))), y = uint16_t(int16_t(std::clamp(r.dy, -reportReach, reportReach)));
  return {r.buttons, uint8_t(x), uint8_t(x >> 8), uint8_t(y), uint8_t(y >> 8), uint8_t(int8_t(std::clamp(r.wheel, -reportWheel, reportWheel))), uint8_t(int8_t(std::clamp(r.pan, -reportWheel, reportWheel)))};
}

// How far Windows moves the pointer for a report. With pointer precision off that is a plain factor for each speed.
// With it on, the length of the report goes through the curve, in lines from point to point; a report on a higher line
// than the one before it goes by the middle of both lines. Measured on 2026-12-28 on Windows Server 2022 and 2025, the
// same through SendInput and the USB mouse. Windows keeps the fraction of a pixel on each axis, with its sign.
class Ballistics {
 public:
  // The length Windows itself goes by: the longer way and half of the shorter one.
  static double length(double x, double y) { x = std::abs(x); y = std::abs(y); return std::max(x, y) + std::min(x, y) / 2; }
  // false: they are the ones it goes by.
  bool use(const Settings& settings) {
    if (asked_ && settings == *asked_) return false;
    asked_ = settings_ = settings; correction_ = kept_ = 1; line_ = 0; times_ = 0;
    plain_ = !settings.enhanced;
    // A curve that does not rise is none.
    for (size_t i = 1; i < settings.curveX.size(); ++i) if (!(settings.curveX[i] > settings.curveX[i - 1]) || !(settings.curveY[i] >= settings.curveY[i - 1])) { settings_.curveX = Settings{}.curveX; settings_.curveY = Settings{}.curveY; break; }
    return true;
  }
  const Settings& settings() const { return settings_; }
  bool exact() const { return plain_ && correction_ == 1; }
  // A count is a whole number of pixels: nothing of one is ever left over.
  bool whole() const { return exact() && pixels(1) == std::floor(pixels(1)); }
  // The pixels of a report of this length, after the reports before it.
  double pixels(double counts) const {
    if (counts <= 0) return 0;
    const int speed = std::clamp(settings_.speed, 1, 20);
    if (plain_) return counts * plainSpeeds[size_t(speed - 1)] * correction_;
    const double at = counts / countsPerInch;
    const size_t own = line(at);
    const double way = own > line_ && line_ ? (on(own, at) + on(line_, at)) / 2 : on(own, at);
    return way * settings_.dpi / 120 * speed / 10 * correction_;
  }
  // The length of a report that moves the pointer so many pixels.
  double counts(double pixels) const {
    if (pixels <= 0) return 0;
    double low = 0, high = 1;
    while (high < reportReach && this->pixels(high) < pixels) { low = high; high *= 2; }
    high = std::min(high, double(reportReach));
    for (int i = 0; i < 20 && high - low > 0.01; ++i) { const double middle = (low + high) / 2; (this->pixels(middle) < pixels ? low : high) = middle; }
    return (low + high) / 2;
  }
  // A report of this length has gone out. true: it stands alone, so that what it does tells how far this PC's pointer goes.
  bool sent(double counts) {
    if (plain_ || counts <= 0) return counts > 0;
    const size_t own = line(counts / countsPerInch);
    const bool alone = own <= line_;
    line_ = own;
    return alone;
  }
  // A report that should have moved the pointer by `expected` moved it by `seen` (lengths). The fractions take less than
  // two pixels from an axis and add less than one. More than that once is a report that came late or somebody else's
  // hand; the same again and again is this PC's own pointer, which goes farther or less far than Windows is known to.
  void learn(double expected, double seen) {
    if (expected < 3) return;
    const double low = (seen - 1.5) / expected, high = (seen + 3) / expected;
    const bool same = times_ && low <= high_ && high >= low_;  // as the ones before it
    if (low <= 1 && high >= 1) { if (!same) times_ = 0; return; }
    if (same) { low_ = std::max(low_, low); high_ = std::min(high_, high); ++times_; }
    else { low_ = low; high_ = high; times_ = 1; }
    if (times_ < 4) return;
    correction_ = std::clamp(correction_ * (low_ + high_) / 2, 0.05, 20.0);
    times_ = 0;
  }
  // Something else moves the pointer too: the reports before that prove nothing.
  void doubt() { times_ = 0; }
  // This PC's pointer goes like that beyond doubt; and back to what was beyond doubt.
  void keep() { kept_ = correction_; }
  void forget() { correction_ = kept_; times_ = 0; }

 private:
  static constexpr std::array<double, 20> plainSpeeds{1.0 / 32, 1.0 / 16, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1,
                                                      1.25, 1.5, 1.75, 2, 2.25, 2.5, 2.75, 3, 3.25, 3.5};
  static constexpr double countsPerInch = 3.5;  // what the curve's x is counted in
  size_t line(double at) const { size_t i = 1; while (i + 1 < settings_.curveX.size() && at > settings_.curveX[i]) ++i; return i; }
  double on(size_t line, double at) const {
    const double x0 = settings_.curveX[line - 1], x1 = settings_.curveX[line], y0 = settings_.curveY[line - 1], y1 = settings_.curveY[line];
    return y0 + (y1 - y0) * (at - x0) / (x1 - x0);
  }
  Settings settings_;
  std::optional<Settings> asked_;
  double correction_ = 1, kept_ = 1, low_ = 0, high_ = 0;  // low_, high_: where the correction must lie, by the last reports
  int times_ = 0;                               // how many of them in a row
  size_t line_ = 0;      // the line of the last report; 0: none known
  bool plain_ = false;
};

// Windows' history of the pointer (GetMouseMovePointsEx): where each of the last 64 movements left it, the newest first, also
// one by less than a pixel, and where an edge would not have held it back. Asked for an entry, by its place and its time or
// just for the newest at a place, it gives that one and those before it: 64, less one for each that has come on top. So how
// many have come is always known, a moment before the pointer moves. Where they left it is known as soon as one is found by
// its place: the pointer's, or the place it was meant to go to. An injected place is kept a pixel beside; it is told together
// with the next one that is found. Measured on 2026-12-28 on Windows Server 2022 and 2025 (2 to 4 us a question).
class Trail {
 public:
  struct Mark {
    Spot at;
    uint32_t tick = 0;
    friend bool operator==(const Mark&, const Mark&) = default;
  };
  // Asks Windows: from this entry on, the newest first. tick 0: from the newest at this place.
  using Ask = std::function<void(const Mark&, std::vector<Mark>&)>;
  static constexpr size_t most = 64;
  // Two looks belong together when so many are in both: the same place in the same tick is no proof. The oldest are not compared:
  // Windows writes the next movement over them before it counts.
  static constexpr size_t common = 16, compared = 48;
  static constexpr int again = 6;  // while it writes, a look may find nothing at all

  explicit Trail(Ask ask) : ask_(std::move(ask)) {}
  // What has come since the last look. at: where one of them may be found, the pointer's place first of all. told: where that
  // left the pointer, the oldest first; on: so many more have come on top of those. false: it cannot say. It begins anew then,
  // from the pointer's place, and what comes from now on is told.
  bool look(const Spot& at, std::vector<Spot>& told, size_t& on) {
    told.clear(); on = 0;
    for (int i = 0; i < again && !last_.empty(); ++i) {
      ask_(last_.front(), now_);
      if (now_.size() < most) {
        // Something is on top of it.
        ask_({at}, place_);
        if (place_.size() > now_.size()) now_.swap(place_);
      }
      size_t more = 0;
      while (more + common <= now_.size() && !std::equal(now_.begin() + ptrdiff_t(more), now_.begin() + ptrdiff_t(std::min({now_.size(), more + last_.size(), more + compared})), last_.begin())) ++more;
      if (more + common <= now_.size()) {
        on = most - now_.size();
        for (size_t n = more; n > 0; --n) told.push_back(now_[n - 1].at);
        if (more) last_.swap(now_);
        return true;
      }
    }
    last_.clear();  // so much has come that too little of the last look is left
    // As long as it has fewer than 64 it does not tell how many are on top.
    for (const Spot& beside : {Spot{0, 0}, Spot{1, 0}, Spot{0, 1}, Spot{1, 1}}) {
      ask_({{at.x + beside.x, at.y + beside.y}}, now_);
      full_ = full_ || now_.size() == most;
      if (full_ && now_.size() >= common) { last_.swap(now_); break; }
    }
    return false;
  }

 private:
  Ask ask_;
  std::vector<Mark> last_, now_, place_;
  bool full_ = false;
};

// One pointer input of the client. place: a pixel of the desktop; absent for movement and for a button or the wheel
// where the pointer is.
struct Event {
  enum class Kind { move, relative, button, wheel };
  Kind kind = Kind::move;
  std::optional<Spot> place;
  int32_t dx = 0, dy = 0;              // relative
  uint8_t button = 0; bool down = false;
  int32_t delta = 0; bool horizontal = false;
};
// What the caller does with an event: nothing more (done, or refused: malformed), inject it as it is (plain), or inject
// it without its place (bare).
enum class Do { done, refused, plain, bare };

// What the client is told: movement or places, where the pointer is, and the room Windows gives it.
struct Told {
  bool movement = false;
  Spot at;
  Room room;
  bool device = false;  // the USB mouse moves the pointer
  friend bool operator==(const Told&, const Told&) = default;
};

struct Counts {
  uint32_t reports = 0;    // sent to the mouse
  uint32_t places = 0;     // places the client named
  uint32_t second = 0;     // reports that corrected an earlier one
  uint32_t missed = 0;     // buttons and turns of the wheel that did not wait until the pointer was at their place
  uint32_t slowestUs = 0;  // the longest a button waited for the pointer
  uint32_t silent = 0;     // reports that did not come (the mouse is let be for a while, HeldPointer::mute)
  uint32_t switches = 0;   // between places and movement
  uint32_t lateUs = 0;     // the longest a report took until Windows had it
  uint32_t lagUs = 0;      // the longest the pointer lagged behind that: programs that watch the mouse
  uint32_t told = 0;       // reports whose coming Windows' history told of
};
// The window in front. window: 0 for none. full: it fills its screen, as a game does.
struct Front { uint64_t window = 0; bool full = false; };
// One window that was in front while the client held the mouse. For the records only: a game that only its player can try tells by it
// why movement was on there, and whether the pointer went as the mouse said. What program it is stays unsaid.
struct Stay {
  enum Of : size_t {
    front,             // how long, like all times here in tenths of a second
    hidden,            // the cursor was hidden, or a picture without a pixel
    bound,             // it was kept on a spot, or put back there
    own,               // the program has a pointer of its own
    stood,             // the hand moved and the pointer did not
    injected,          // inputs that went in without the USB mouse
    sent, told,        // reports with movement, and movements in Windows' history
    strays,            // times something else moved the pointer
    counts, pixels,    // how far the mouse went, and the pointer
    ago,               // how long since it was in front, as far as the client held the mouse
    numbers
  };
  uint64_t window = 0, atUs = 0;  // atUs: when it was in front the last time
  bool full = false;
  uint8_t speed = 0;              // Windows' pointer speed (1..20), and 32 more with pointer precision
  uint8_t why = 0;                // what the program's own pointer was known by (HeldPointer::own)
  static constexpr uint8_t taken = 1, putBack = 2, still = 4;  // taken from its places; put back on a spot again; it did not follow the hand
  std::array<double, numbers> of{};
};

// Whether an application hides the cursor, from what Windows says of it (GetCursorInfo) each time it is read. Windows puts the cursor away
// while a pen or a finger is used. Windows 11 and Windows Server 2025 (26100) keep no picture of it then, and with the first mouse input that
// follows the cursor reads as nobody's (not put away, no picture) until Windows has given it a picture again: that is exactly what an
// application's own hiding reads as (ShowCursor(false), SetCursor(null)). Measured on 2026-12-31 on GitHub's Windows Server 2025: 4 to 7 ms
// as a rule, 16 ms at most and 475 ms once in 148 with nothing else running; but for as long as Windows shows that a program is starting
// (the cursor with the ring: up to seven seconds after a program was started that shows no window), 4.5 s at most in 102. Windows Server
// 2022 keeps the picture and has no such moment. So after a pen a cursor without a picture is no hiding until it has been without one for
// `backMs`, unless it was hidden as the pen came: an application that begins to hide it while the pen is used is told that much later.
class CursorShown {
 public:
  // unknown: Windows does not say. away: put away for a pen or a finger. none: no picture, or one that is not shown. blank: a picture
  // without a pixel. picture: shown.
  enum class Reads : uint8_t { unknown, away, none, blank, picture };
  static constexpr uint64_t backMs = 5000;
  static constexpr uint64_t apartMs = 1000;  // readings further apart say nothing of each other: the next one is a first one
  bool operator()(Reads reads, uint64_t nowMs) {
    if (reads == Reads::unknown) return true;
    if (read_ && nowMs - atMs_ > apartMs) { shown_ = true; pen_ = counts_ = false; withoutMs_ = 0; }
    const uint64_t passed = read_ ? nowMs - atMs_ : 0;
    read_ = true; atMs_ = nowMs;
    switch (reads) {
      case Reads::away:
        pen_ = true; counts_ = false;
        return true;
      case Reads::none:
        if (!pen_ || !shown_) { pen_ = counts_ = false; return shown_ = false; }
        // The time between two such readings in a row: a pen that comes back in between does not begin it anew.
        if (std::exchange(counts_, true)) withoutMs_ += passed;
        if (withoutMs_ < backMs) return true;
        pen_ = counts_ = false; withoutMs_ = 0;
        return shown_ = false;
      default:
        pen_ = counts_ = false; withoutMs_ = 0;
        return shown_ = reads == Reads::picture;
    }
  }
  // Windows has given the cursor no picture yet after a pen, and that is not taken for hiding.
  bool waits() const { return counts_; }

 private:
  bool read_ = false;
  bool shown_ = true;    // by the last reading that settled it: a picture, or none that was a hiding
  bool pen_ = false;     // a pen or a finger has been used since
  bool counts_ = false;  // the last reading was one without a picture after it
  uint64_t atMs_ = 0, withoutMs_ = 0;
};

class HeldPointer {
 public:
  struct Os {
    std::function<std::optional<Spot>()> at;     // the pointer, as programs see it (GetCursorPos)
    std::function<bool(const Spot&, std::vector<Spot>&, size_t&)> trail;  // Trail::look
    std::function<Room()> room;                  // GetClipCursor, on the desktop
    std::function<bool()> shown;                 // no application hides the cursor
    std::function<Front()> front;                // not given: always the same one
    std::function<Settings()> settings;
    std::function<uint64_t()> nowUs;
    std::function<void(uint32_t)> pause;         // about so many microseconds
    std::function<bool()> listed;                // Windows has taken the USB mouse up as one of its own; not given: it has
    std::function<bool(const Report&)> report;   // the USB mouse; false: it takes nothing now
    std::function<void(const Spot&)> put;        // the pointer brought to a place without the USB mouse (SendInput)
    std::function<void(int32_t, int32_t)> nudge; // movement without it
    std::function<void(uint8_t)> lift;           // these buttons go up without it
    std::function<void(const Told&)> tell;
  };
  // How long nothing has come from the mouse while a report is on its way (0.6 s was measured where every processor has two
  // programs that want all of it). After that the mouse is given up, places are injected, and it is asked until it answers.
  static constexpr uint64_t lostUs = 3000000, askUs = 1000000;
  // While the first answer may still come (answerUntilUs_) sooner, where something else has moved the pointer since: that may have come over the
  // answer. Then less and less often.
  static constexpr uint64_t askFirstUs = 60000;
  // The same where Windows' history says nothing: from a mouse that has moved the pointer, and from one that has not yet. Then
  // it is let be for a while.
  static constexpr uint64_t stoodUs = 200000;     // this has not looked for so long: it did not run
  static constexpr uint64_t blindUs = 1000000, strangeUs = 30000;
  static constexpr uint64_t forgetUs = 100000;    // it has said nothing for so long: whether the mouse is there is not asked of it any more
  static constexpr int32_t askRoom = 12;          // pixels: the answer to a question stays within them
  static constexpr uint64_t greetUs = 2000;       // its first answer is waited for so long before the client is told
  // A movement is counted, and found by the place it goes to, 0.05 to 0.55 ms before the pointer moves. Between the two Windows
  // asks the programs that watch the mouse (WH_MOUSE_LL), one movement after the other: as long as they take, up to a second
  // (measured 2026-12-28; one may also keep a movement from the pointer).
  static constexpr uint64_t comesUs = 1500, foundUs = 400, watchedUs = 1100000;
  // Not so long where the history does not say that it was ours: something else may have moved the pointer.
  static constexpr uint64_t unsureUs = 100000;
  static constexpr uint64_t untoldUs = 3000;      // where the history says nothing: a report that may move nothing has come by then
  // One sent before the history began to tell, or while something else moved the pointer; and an injected place that the history has and the
  // pointer does not go to, for a program may have dropped it.
  static constexpr uint64_t beforeUs = 30000;
  // How long a button waits for the pointer at its place: for a report that is late (0.6 ms is much; for two of them it is twice
  // as long), and where it is not known yet how far a report goes. After that it goes right behind the report, and may be a pixel
  // beside.
  static constexpr uint64_t behindLateUs = 8000, buttonUs = 60000;
  static constexpr uint64_t muteUs = 100000, muteMostUs = 32000000;
  static constexpr uint64_t listedUs = 20000;     // how often Windows is asked for a mouse it has not taken up yet
  static constexpr int tries = 8;                 // reports for one place
  static constexpr int32_t same = 2;              // pixels: the same place
  static constexpr int32_t tiny = 48;             // a room narrower than this keeps the pointer on a spot
  static constexpr int pullsUntil = 3;            // the same spot so often: an application puts the pointer back
  static constexpr uint64_t freeAfterUs = 300000; // so long away from that spot: it does no more
  // An application's own pointer. So often something else took the pointer from where the mouse had just brought it (soonUs), and it
  // never obeyed for a while in between (obeyUs); or it was put back on a spot, that ended, and it was put back again before it had
  // obeyed for even a few frames (relapseUs). Not while a button is down: many a program moves the pointer then, to turn its view or to go
  // on beyond an edge.
  static constexpr int straysUntil = 6;
  static constexpr uint64_t soonUs = 50000, obeyUs = 100000, relapseUs = 60000;
  // Under movement the strokes of the hand, each from one rest to the next, tell whether the pointer is Windows' again: it has gone so
  // many pixels, to where Windows takes it by those reports. The rest is longer than a frame of a game. An application's pointer that goes
  // nearly as far as Windows' looks like it now and then: so many strokes in a row have to say so, and if it was the application's all the
  // same, a short time after that, so many times more the next time.
  static constexpr double strokeLeast = 200, strokePart = 0.05;
  static constexpr uint64_t strokeEndUs = 40000, relapsedUs = 60000000;
  static constexpr int strokesFirst = 3, strokesMore = 4, strokesMost = 192;
  static constexpr double stayLeast = 30;         // a window in front so long gets a record (tenths of a second)
  // The pointer stands still: the client's mouse has gone so far since the pointer last moved (pixels, or counts), and moved so lately.
  // After so long movement goes on instead of places, for that always gets through. Not for a mouse whose report has not come yet, on a PC
  // that is busy (a program that watches the mouse is let go by Windows after 0.3 s, unless it was told otherwise).
  static constexpr double handFrom = 40;
  static constexpr int32_t withHand = 4;
  static constexpr uint64_t handUs = 50000, standsUs = 500000;
  static constexpr size_t staysTold = 4, staysKept = 32;
  static constexpr uint64_t hiddenUs = 30000, shownUs = 6000, roomUs = 30000;  // how long a change lasts before it is told
  static constexpr uint64_t settingsUs = 50000;
  static constexpr uint64_t restUs = 3000;        // an injected position has reached the pointer by then
  static constexpr uint64_t behindUs = 2000;      // a button or the wheel has reached the application by then
  static constexpr uint64_t goneUs = 200000;      // what the mouse was told so shortly before it went may not have reached it
  static constexpr uint64_t looseUs = 100000;     // movement that nobody waits for has come by then
  // So long after the last word of a finger or a pen the pointer may still go with it.
  static constexpr uint64_t fingerUs = 1000000;
  // A place and the pixels beside it, the nearest first.
  static constexpr std::array<Spot, 9> around{{{0, 0}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}}};

  explicit HeldPointer(Os os) : os_(std::move(os)) {}

  bool on() const { return on_; }
  bool device() const { return device_ && (movement_ || alive_ || !works_); }
  bool movement() const { return movement_; }
  const Counts& counts() const { return counts_; }
  // The windows worth a record: a few seconds in front, those that filled the screen first, then the longest.
  std::vector<Stay> stays() const {
    std::vector<Stay> out;
    for (const Stay& stay : stays_) if (stay.of[Stay::front] >= stayLeast) { out.push_back(stay); out.back().of[Stay::ago] = double(os_.nowUs() - stay.atUs) / 100000; }
    std::sort(out.begin(), out.end(), worthier);
    if (out.size() > staysTold) out.resize(staysTold);
    return out;
  }

  // The client holds the mouse, or no longer does; `device`: the USB mouse takes reports. Each `on` is answered (tell).
  // A button that is down when the hold ends stays down until its own release comes (event). Where the mouse is gone by
  // then, that release is the caller's.
  void hold(bool on, bool device) {
    if (!device) {
      if (raised_ && os_.nowUs() - raisedAtUs_ < goneUs) lift(raised_);
      raised_ = 0;
      if (const uint8_t held = std::exchange(buttons_, uint8_t(0))) { orphans_ |= held; if (send({})) pressedAtUs_ = os_.nowUs(); }
    }
    const bool had = device_;
    asked_ = on && device;
    // What was on its way to a mouse that has gone does not come.
    if (asked_ && !had) { muteUntilUs_ = 0; mutedUs_ = muteUs; alive_ = false; answerUntilUs_ = os_.nowUs() + lostUs; forget(); }
    device_ = asked_ && (had || listed());
    if (on != on_) {
      on_ = on; want_.reset(); rest_.reset(); anchor_.reset(); told_.reset(); seen_.reset(); forget();
      settled_ = true; movement_ = pulled_ = exact_ = raced_ = false; pulls_ = strays_ = 0; settingsRead_ = false;
      hidden_ = kept_ = false; fine_ = {}; stood_.reset(); handWay_ = 0; standsUs_ = 0; obeyedMostUs_ = relapseUs; ownIn_ = ownEndedAtUs_ = 0; strokes_ = 0; strokesAsked_ = strokesFirst;
      if (on) works_ = false;  // the history may say nothing where the pointer is kept on one pixel, as it is the first time
    } else if (had && !device_ && !settled_) {
      inject();  // the mouse has gone in the middle of a way
    }
    say_ = on;
    if (!on_) return;
    // On a PC that is not busy the mouse has answered in a moment: the client is told with that.
    for (const uint64_t until = os_.nowUs() + greetUs; !look(until) && os_.pause;) os_.pause(25);
  }
  // What the client is told is meant for another rectangle now: once more.
  void again() { if (on_) { say_ = true; look(); } }
  // Another desktop takes the input now (the secure desktop): nothing stays pressed and nothing more is brought to a place.
  // A client that was told movement (a game hides its cursor) keeps its own pointer away and sends movement, which the
  // prompt there does not take: it is told places for as long, so that the prompt can be pointed at. Back on the desktop
  // the next look tells how the pointer stands there.
  void pause() {
    letGo(); rest_.reset(); forget(); settled_ = true;
    if (on_ && os_.tell && told_ && told_->movement) { told_->movement = false; os_.tell(*told_); }
  }
  // Every button this mouse holds, or held as it went, goes up.
  void letGo() {
    const uint8_t held = std::exchange(buttons_, uint8_t(0)), orphans = std::exchange(orphans_, uint8_t(0));
    if (held && send({})) pressedAtUs_ = os_.nowUs();
    if (const uint8_t left = usable() || !silent() ? orphans : uint8_t(orphans | held)) lift(left);
  }
  bool holdsButtons() const { return buttons_ != 0; }
  // Something is injected next (a key, text, a place): it goes in behind the mouse's buttons and wheel, also where all of it
  // came at once after a pause of the network. A Ctrl+click stays one.
  void behind() {
    while (pressedAtUs_ && os_.pause && os_.nowUs() - pressedAtUs_ < behindUs) os_.pause(100);
    pressedAtUs_ = 0;
  }

  // A finger or a pen is used beside the mouse: Windows brings the pointer to it, and a finger that drags a line (edge_grab.hpp) does so with the
  // pointer. Said again while it goes on. What moves the pointer for a while is that, and no application with a pointer of its own.
  void finger() { fingerUntilUs_ = os_.nowUs() + fingerUs; }

  Do event(const Event& e) {
    const bool held = on_;
    const Do what = take(e);
    if (held && (what == Do::plain || what == Do::bare)) ++here().of[Stay::injected];
    return what;
  }

  // While nothing comes: what is still missing to the last place, and what the application does with the cursor.
  // Answers how many microseconds may pass until the next call.
  uint32_t tick() {
    if (!on_) return 100000;
    look();
    if (!settled_ && !movement_ && device_) (void)step();
    // A report needs about a quarter of a millisecond to the pointer.
    const Flight* flight = awaited();
    const uint64_t since = os_.nowUs() - (flight ? flight->atUs : behindAtUs_);
    return settled_ ? air_.empty() && !lags() ? 8000 : 2000 : (flight || lags()) && since < 1500 ? 300 : 1000;
  }

 private:
  Do take(const Event& e) {
    if (!on_) {
      // Pressed by the USB mouse while the client held it: it comes up the same way.
      if (e.kind == Event::Kind::button) orphans_ = uint8_t(orphans_ & ~e.button);
      if (e.kind != Event::Kind::button || e.down || !(buttons_ & e.button)) return Do::plain;
      buttons_ = uint8_t(buttons_ & ~e.button);
      if (e.place && os_.put) os_.put(*e.place);
      if (silent()) lift(e.button);
      return raise(e.button, {}) ? Do::done : Do::plain;
    }
    look();
    switch (e.kind) {
      case Event::Kind::move:
        if (!e.place) return Do::refused;
        ++counts_.places;
        if (want_) hand(double(e.place->x) - want_->x, double(e.place->y) - want_->y);
        return go(*e.place);
      case Event::Kind::relative:
        settled_ = true; hand(e.dx, e.dy);
        return usable() && moved(e.dx, e.dy) ? Do::done : Do::plain;
      case Event::Kind::button: {
        const uint8_t held = buttons_;
        orphans_ = uint8_t(orphans_ & ~e.button);
        // A button goes up the way it went down.
        if (e.down ? !usable() : !(held & e.button)) return without(e.place);
        Plan rest;
        if (e.place) { ++counts_.places; (void)go(*e.place); if (!movement_) rest = settle(); }
        if (e.down && !usable()) return e.place && !movement_ ? Do::plain : Do::bare;
        if (e.down) {
          buttons_ = uint8_t(held | e.button); raised_ = uint8_t(raised_ & ~e.button);
          if (press({buttons_}, rest)) { pressedAtUs_ = os_.nowUs(); return Do::done; }
          buttons_ = held;
          return e.place && !movement_ ? Do::plain : Do::bare;
        }
        buttons_ = uint8_t(held & ~e.button);
        // The mouse does not answer. The button goes up at its place without it; its own report follows, for a game that reads the
        // mouse.
        if (e.place && !movement_ && !usable()) { inject(); lift(e.button); }
        if (raise(e.button, rest)) return Do::done;
        return e.place && !movement_ ? Do::plain : Do::bare;
      }
      case Event::Kind::wheel: {
        if (movement_ && device_) {
          // A game gets the mouse's: a fine wheel's steps are added up to whole ones, and what is left waits for the next.
          if (e.place) { ++counts_.places; (void)go(*e.place); }
          int32_t& left = fine_[e.horizontal];
          if ((left < 0) != (e.delta < 0)) left = 0;
          left += e.delta;
          const int32_t whole = std::clamp(left / 120, -reportWheel, reportWheel);
          left -= whole * 120;
          if (!whole) return Do::done;
          if (!send({buttons_, 0, 0, e.horizontal ? 0 : whole, e.horizontal ? whole : 0})) return Do::bare;
          pressedAtUs_ = os_.nowUs();
          return Do::done;
        }
        const int32_t notches = e.delta / 120;
        // A fine wheel's steps are smaller than this mouse can say.
        if (!usable() || !notches || e.delta % 120 || std::abs(notches) > reportWheel) return without(e.place);
        Plan rest;
        if (e.place) { ++counts_.places; (void)go(*e.place); if (!movement_) rest = settle(); }
        if (usable() && press({buttons_, 0, 0, e.horizontal ? 0 : notches, e.horizontal ? notches : 0}, rest)) { pressedAtUs_ = os_.nowUs(); return Do::done; }
        return e.place && !movement_ ? Do::plain : Do::bare;
      }
    }
    return Do::refused;
  }

  // What Windows has kept of a pixel on one axis: somewhere from lo to hi. What a report really does narrows it down.
  struct Kept {
    double lo = -1, hi = 1;
    // What to go by. whole: it is nothing unless it is known better (a part may be left from before the options were changed).
    double most(bool whole) const { return whole && lo <= 0 && hi >= 0 ? 0 : (lo + hi) / 2; }
    // A report of `way` pixels moved the pointer by `seen`. false: that cannot have been the report alone.
    bool after(double way, int32_t seen, bool exact) {
      const double slack = exact ? 0 : 0.01 + std::abs(way) * 0.0005, from = lo + way - slack - seen, to = hi + way + slack - seen;
      lo = std::max(from, seen > 0 ? 0.0 : -1.0); hi = std::min(to, seen < 0 ? 0.0 : 1.0);
      if (lo <= hi) return true;
      lo = seen > 0 ? 0 : -1; hi = seen < 0 ? 0 : 1;  // only the sign is known
      return false;
    }
  };
  // A report on its way: where the pointer is before it and after it, the same without an edge (as the history has it), and what
  // Windows keeps of a pixel then, as far as that is known; how far it goes on each axis (what was kept before comes on top);
  // whether it must move the pointer (also where that goes a third less far than expected); whether what it does tells how far
  // this PC's pointer goes; and whether Windows' history tells of its coming.
  // asks: only to hear whether the mouse is there. passed: something else has moved the pointer since; over: nobody waits for it
  // any more, for it may have come with that; lost: given up. It may come all the same.
  struct Flight {
    Spot from, goal, beyond; double keptX = 0, keptY = 0, wx = 0, wy = 0; bool sure = false, tells = false, told = false; uint64_t atUs = 0;
    bool asks = false, passed = false, over = false, lost = false;
  };
  struct Plan { int32_t cx = 0, cy = 0; double score = 0, wx = 0, wy = 0, length = 0; };
  enum class Step { there, sent, waits, stuck };

  // A button or the wheel that does not go through the USB mouse: injected where that has brought the pointer, at its place
  // when there is no such mouse or it is late, or where the pointer is.
  Do without(const std::optional<Spot>& spot) {
    if (!spot) return Do::plain;
    ++counts_.places;
    if (!movement_ && usable()) {
      (void)go(*spot); (void)settle();
      // It goes in where programs see the pointer.
      for (const uint64_t from = os_.nowUs(); lags() && os_.pause && os_.nowUs() - from < behindLateUs;) { os_.pause(25); (void)see(); }
      if (usable() && !awaited()) return Do::bare;
    }
    const auto before = std::exchange(want_, spot);
    if (!movement_) { settled_ = true; left(*spot); return Do::plain; }
    push(before, *spot);
    return Do::bare;
  }
  Do go(const Spot& spot) {
    const auto before = std::exchange(want_, spot);
    if (movement_) { push(before, spot); return Do::done; }
    if (!usable()) { left(spot); return Do::plain; }
    tries_ = 0; settled_ = false;
    (void)step();
    return device_ ? Do::done : Do::plain;
  }
  // Injected at a place: Windows brings the pointer there in a moment (restUs).
  void left(const Spot& spot) { rest_ = inside(spot); restAtUs_ = os_.nowUs(); restTold_ = restGone_ = false; onwards(*rest_); }
  // The pointer is here now: the reports in the air go on from there.
  void onwards(Spot from) {
    for (Flight& flight : air_) {
      if (flight.from == from) return;
      flight.beyond = {flight.beyond.x + from.x - flight.from.x, flight.beyond.y + from.y - flight.from.y};
      flight.from = from; from = flight.goal = inside(flight.beyond);
    }
  }
  // Places while an application takes movement only: the way between them.
  void push(const std::optional<Spot>& before, const Spot& spot) {
    settled_ = true;
    if (!before || *before == spot) return;
    const int32_t dx = spot.x - before->x, dy = spot.y - before->y;
    if (usable() && moved(dx, dy)) return;
    if (os_.nudge) { ++here().of[Stay::injected]; os_.nudge(dx, dy); }
  }
  // Movement as it came. Where it leaves the pointer nobody asks.
  bool moved(int32_t dx, int32_t dy) {
    rest_.reset(); forget(); keptX_ = keptY_ = {}; looseAtUs_ = os_.nowUs();
    if (!send({buttons_, dx, dy, 0, 0}, true)) return false;
    const double length = Ballistics::length(dx, dy); strokeOn_ = true;
    if (length > 0) { const double factor = ballistics_.pixels(length) / length; meantX_ += dx * factor; meantY_ += dy * factor; }
    if (const Spot to{strokeFrom_.x + int32_t(meantX_), strokeFrom_.y + int32_t(meantY_)}; !(inside(to) == to)) strokeCut_ = true;
    (void)ballistics_.sent(length);
    return true;
  }
  // A button of this mouse goes up (it is no longer in buttons_).
  bool raise(uint8_t button, const Plan& rest) {
    if (!press({buttons_}, rest)) return false;
    pressedAtUs_ = os_.nowUs();
    if (pressedAtUs_ - raisedAtUs_ >= goneUs) raised_ = 0;
    raised_ |= button; raisedAtUs_ = pressedAtUs_;
    return true;
  }
  void lift(uint8_t buttons) { if (os_.lift) os_.lift(buttons); }
  bool send(Report report, bool loose = false) {
    report.whole = !loose; report.alone = !movement_ && works_ && !alive_;
    if (!os_.report || !os_.report(report)) return false;
    ++counts_.reports;
    if (on_ && (report.dx || report.dy)) { ++here().of[Stay::sent]; here().of[Stay::counts] += std::hypot(double(report.dx), double(report.dy)); }
    return true;
  }
  static bool nearTo(const Spot& a, const Spot& b) { return std::abs(a.x - b.x) <= same && std::abs(a.y - b.y) <= same; }

  Spot inside(const Spot& spot) const { return room_.valid() ? room_.inside(spot) : spot; }
  // Does the next report wait for this one? Not for a question once one has been answered.
  bool waited(const Flight& flight) const { return !flight.lost && !flight.over && !(flight.asks && alive_); }
  const Flight* awaited() const { for (const Flight& flight : air_) if (waited(flight)) return &flight; return nullptr; }
  // The mouse is asked anew at once where a question was among them.
  void forget() { air_.clear(); late_ = false; askAtUs_ = 0; questions_ = 0; }
  // A movement has come and is not explained yet (see).
  bool comes() const { return coming_ || movedAtUs_; }
  // Programs do not see the pointer yet where Windows has it.
  bool lags() const { return !behind_.empty(); }

  // One look at the pointer and, when the last report has come, the next one.
  Step step(bool button = false) {
    if (!see() || !want_ || movement_ || !usable()) { settled_ = true; return Step::stuck; }
    const Spot at = *seen_, to = inside(*want_);
    if (const Flight* flight = awaited()) {
      if (comes() || os_.nowUs() - std::max(flight->atUs, cameAtUs_) < (exact_ ? lostUs : alive_ ? blindUs : strangeUs)) return Step::waits;
      mute();
      return Step::stuck;
    }
    // Where a program takes its time with each movement they must not wait in a row. A button need not wait for that: Windows
    // takes it behind them.
    if (lags() && !button) return Step::waits;
    const int32_t dx = to.x - at.x, dy = to.y - at.y;
    const bool whole = ballistics_.whole();
    const Plan next = dx || dy ? plan(dx, dy, keptX_.most(whole), keptY_.most(whole)) : Plan{};
    // There, or as near as this mouse can bring it.
    const bool there = !next.cx && !next.cy;
    if (there || tries_ >= tries) { settled_ = true; rest_ = at; restAtUs_ = 0; return there ? Step::there : Step::stuck; }
    if (fly(at, keptX_.most(whole), keptY_.most(whole), next, {buttons_})) return Step::sent;
    asked_ = device_ = false; settled_ = true;
    return Step::stuck;
  }
  // A report with movement in it, from where the pointer is or will be.
  bool fly(const Spot& from, double keptX, double keptY, const Plan& next, Report report) {
    report.dx = next.cx; report.dy = next.cy;
    if (!send(report)) return false;
    if (tries_++) ++counts_.second;
    rest_.reset();
    const double x = keptX + next.wx, y = keptY + next.wy;
    const Spot goal{from.x + int32_t(x), from.y + int32_t(y)};
    // Only a movement that stays off the edges says how far a report goes.
    const bool off = room_.valid() && goal.x > room_.left && goal.x < room_.right - 2 && goal.y > room_.top && goal.y < room_.bottom - 2;
    air_.push_back({from, inside(goal), goal, x - int32_t(x), y - int32_t(y), next.wx, next.wy, std::max(std::abs(next.wx), std::abs(next.wy)) * 0.7 >= 2, ballistics_.sent(next.length) && off, exact_, os_.nowUs()});
    return true;
  }
  // Is it there? A few counts, up and to the left or away from an edge that would cut them: Windows keeps an injected place a pixel
  // beside at most, so that is not taken for their answer. They may be lost, and one that comes late does no harm. Not while other
  // movement comes: where the history says nothing the two would look like one.
  void ask(const Spot& at) {
    const uint64_t now = os_.nowUs();
    if (!device_ || movement_ || !exact_ || alive_ || now < askAtUs_ || comes()) return;
    const auto away = [](int32_t from) { return from < askRoom ? 3 : -3; };
    const Plan few = plan(room_.valid() ? away(at.x - room_.left) : -3, room_.valid() ? away(at.y - room_.top) : -3, 0, 0);
    if (!send({buttons_, few.cx, few.cy}, true)) { asked_ = device_ = false; return; }
    const Spot goal{at.x + int32_t(few.wx), at.y + int32_t(few.wy)};
    air_.push_back({at, inside(goal), goal, 0, 0, few.wx, few.wy, true, false, true, now, true});
    (void)ballistics_.sent(few.length);
    askAtUs_ = now + askUs; ++questions_;
  }
  // The report of a button or the wheel. `rest`: what is missing to its place once the last one in the air has come.
  // Windows moves the pointer first.
  bool press(const Report& report, const Plan& rest) {
    if ((!rest.cx && !rest.cy) || air_.empty()) return send(report);
    const Flight last = air_.back();
    return fly(last.goal, last.keptX, last.keptY, rest, report);
  }
  // The counts that bring the pointer by dx, dy, with the fractions Windows has kept: the best of those around the
  // plain answer. Where none comes nearer than where it is (one count is too little, two are too much), one that moves
  // nothing yet and leaves Windows nearer to the next pixel, for the report after it. None at all when there is none either.
  Plan plan(int32_t dx, int32_t dy, double keptX, double keptY) const {
    // Whole pixels beside the place first, then how near the middle of its pixel: what is not known exactly errs least there.
    const auto beside = [](int32_t x, int32_t y) { x = std::abs(x); y = std::abs(y); return double(std::max(x, y) * 4 + x + y) * 100; };
    const auto middle = [](int32_t way) { return way + (way > 0) * 0.5 - (way < 0) * 0.5; };
    const double wayX = dx ? middle(dx) - keptX : 0, wayY = dy ? middle(dy) - keptY : 0, length = Ballistics::length(wayX, wayY);
    const double part = length > 0 ? ballistics_.counts(length) / length : 0;
    const auto counts = [&](double way) { return int32_t(std::lround(std::clamp(way * part, -double(reportReach - 2), double(reportReach - 2)))); };
    const int32_t cx = counts(wayX), cy = counts(wayY);
    Plan best, nearer; best.score = beside(dx, dy) - 50; nearer.score = beside(dx, dy) + std::abs(keptX - middle(dx)) + std::abs(keptY - middle(dy)) - 0.25;
    for (int32_t x = cx - 2; x <= cx + 2; ++x) for (int32_t y = cy - 2; y <= cy + 2; ++y) {
      if (!x && !y) continue;
      const double size = Ballistics::length(x, y), factor = ballistics_.pixels(size) / size, wx = x * factor, wy = y * factor;
      const double tx = keptX + wx, ty = keptY + wy;
      const double score = beside(dx - int32_t(tx), dy - int32_t(ty)) + std::abs(tx - middle(dx)) + std::abs(ty - middle(dy));
      if (score < best.score) best = Plan{x, y, score, wx, wy, size};
      else if (score < nearer.score && !int32_t(tx) && !int32_t(ty)) nearer = Plan{x, y, score, wx, wy, size};
    }
    return best.cx || best.cy ? best : nearer;
  }

  // Where the pointer is now, and which of the reports in the air have come.
  std::optional<Spot> see() {
    auto at = os_.at();
    if (!at) return at;
    if (!seen_) seen_ = *at;
    size_t on = 0;
    const bool told = heardOf(*at, on) && !mum_;
    const uint64_t now = os_.nowUs();
    if (told) toldAtUs_ = now; else if (now - toldAtUs_ >= forgetUs) works_ = false;
    std::erase_if(air_, [&](const Flight& flight) { return ((flight.lost || flight.over) && now - flight.atUs > 2 * lostUs) || (flight.asks && (!works_ || now - flight.atUs > askUs)); });
    if (!told || !exact_) {
      // The history says nothing, or begins to: the pointer's place alone tells what has come until now. Where it said something
      // until now, much has come: that is no silent mouse.
      if (exact_) cameAtUs_ = now;
      if (told) tellsAtUs_ = now;
      exact_ = told; works_ = works_ || told; pending_ = on; coming_ = 0; movedAtUs_ = 0; behind_.clear(); raced_ = false;
      for (Flight& flight : air_) flight.told = false;
      if (*at == *seen_) still(now); else { (void)came(*seen_, *at, now); seen_ = *at; }
      return at;
    }
    // An injected place is in the history at once. Where nothing at all has come, a program has dropped it: the pointer is where it was, and
    // one of ours that was to go to the same place is not taken for it.
    if (rest_ && restAtUs_ && !restTold_ && !restGone_ && newsAtUs_ < restAtUs_ && now - restAtUs_ >= foundUs) { restGone_ = true; onwards(*seen_); }
    bool heard = hear(now);
    size_t coming = on - std::min(on, pending_);
    // More have come than the pointer shows: those of ours are found where they were to go, at once or a moment later.
    if (coming && (coming > coming_ || heard || now - comingAtUs_ < comesUs)) {
      for (size_t n = std::min(coming, air_.size()); n > 0 && coming; --n) {
        const Flight flight = air_[n - 1];
        if (flight.lost || flight.over) continue;
        bool found = false;
        for (const Spot& beside : around) {
          if (!heardOf({flight.beyond.x + beside.x, flight.beyond.y + beside.y}, on)) { exact_ = false; cameAtUs_ = now; return at; }
          if ((found = hear(now))) break;
        }
        if (found) { heard = true; coming = on - std::min(on, pending_); break; }
      }
    }
    if (heard) { at = os_.at(); if (!at) return at; }
    if (coming != coming_ || heard) { coming_ = coming; comingAtUs_ = now; }
    follow(*at, now);
    const bool moved = !(*at == *seen_) && !lags();
    if (!moved) movedAtUs_ = 0; else if (!movedAtUs_) movedAtUs_ = now;
    if (!coming && !moved) { raced_ = raced_ && lags(); still(now); return at; }
    // The history does not find it: an edge has held the pointer back, or a place was injected. Or the pointer has moved
    // without a movement: its room has changed. One of ours that is to move the pointer and has not yet: a program holds it up.
    const Flight* flight = awaited(); const bool held = !moved && flight && !flight->asks && !flight->passed && !raced_ && !(flight->goal == *seen_);
    if (moved ? now - movedAtUs_ >= foundUs : !lags() && now - comingAtUs_ >= (held ? unsureUs : comesUs)) {
      for (size_t i = 1; i < coming && !air_.empty() && !air_[0].asks; ++i) (void)take(0);
      if (coming) (void)came(*seen_, *at, now);
      else if (flight && fits(*flight, *seen_, *at)) {
        // Just where the mouse was to bring it, and the history has nothing of that. Nothing at all since: it stands still, and the
        // pointer's place tells alone until something new is in it.
        if (flight->atUs > newsAtUs_) { mum_ = true; exact_ = false; }
        (void)came(*seen_, *at, now);
      } else keptX_ = keptY_ = {};
      seen_ = *at; movedAtUs_ = 0; pending_ += coming; coming_ = 0; behind_.clear();
    }
    return at;
  }
  // Asks the history (Trail::look, into trail_). What has come since the last time counts for the window in front, found or not; not
  // what came before the history began to tell, or before the lock.
  bool heardOf(const Spot& at, size_t& on) {
    if (!os_.trail || !os_.trail(at, trail_, on)) return false;
    const double more = double(trail_.size() + on) - double(std::exchange(onTop_, on));  // those found now that were on top before are not new
    if (exact_) here().of[Stay::told] += more;
    if (more != 0) { newsAtUs_ = os_.nowUs(); mum_ = false; }
    return true;
  }
  // What the history has told of (trail_). Those that the pointer's place has told of already come first.
  bool hear(uint64_t now) {
    const size_t known = std::min(pending_, trail_.size());
    pending_ -= known;
    // An injected place is the last that looks like it.
    size_t given = trail_.size();
    while (given > 0 && !itself(trail_[given - 1])) --given;
    if (given) restTold_ = true;
    for (size_t i = known; i < trail_.size(); ++i) {
      const Spot from = *seen_;
      seen_ = i + 1 == given ? put() : came(from, trail_[i], now);
      if (!(*seen_ == from)) { behind_.push_back(from); behindAtUs_ = now; }
    }
    return !trail_.empty();
  }
  // Where programs see the pointer on its way after the history.
  void follow(const Spot& at, uint64_t now) {
    if (lags()) counts_.lagUs = std::max(counts_.lagUs, uint32_t(std::min<uint64_t>(now - behindAtUs_, UINT32_MAX)));
    if (at == *seen_) { behind_.clear(); return; }
    size_t i = behind_.size();
    while (i > 0 && !(behind_[i - 1] == at)) --i;
    if (!i) { behind_.clear(); return; }  // elsewhere: something has moved it without a movement
    if (i > 1) { behind_.erase(behind_.begin(), behind_.begin() + ptrdiff_t(i - 1)); behindAtUs_ = now; }
    // A program has kept the movement from the pointer. Or another movement went over one that programs did not see yet; or one has come
    // after it, and brought the pointer back to where it was before: Windows takes none before the one in front of it is through.
    const bool over = raced_ || (coming_ && now - comingAtUs_ >= comesUs), injected = rest_ && restAtUs_;
    if (now - behindAtUs_ >= (over ? comesUs : injected ? beforeUs : watchedUs)) { behind_.clear(); seen_ = at; }
  }
  // One movement of the pointer: a report in the air, a place that was injected, or somebody else. Answers where that leaves the
  // pointer.
  Spot came(const Spot& from, const Spot& left, uint64_t now) {
    const Spot to = inside(left);
    if (pulled_ && nearTo(to, *anchor_)) pulledAtUs_ = now;
    if (itself(to)) { restTold_ = true; return put(); }
    const bool injected = rest_ && !awaited() && now < restAtUs_ + restUs, ours = !injected && landed(from, left);
    if (!ours) keptX_ = keptY_ = {};  // what Windows keeps of a pixel is not known then
    if (!ours && !injected) strange(from, to, now);
    onwards(to);
    return to;
  }
  // The injected place that has not come yet: Windows keeps it as it is, or a pixel beside.
  bool itself(const Spot& to) const { return rest_ && restAtUs_ && !restTold_ && !restGone_ && !(((to.x - rest_->x) | (to.y - rest_->y)) & ~1); }
  Spot put() { keptX_ = keptY_ = {}; return *rest_; }
  // Something else has moved the pointer.
  void strange(const Spot& from, const Spot& to, uint64_t now) {
    for (Flight& flight : air_) {
      if (flight.asks && !flight.passed && now < answerUntilUs_) askAtUs_ = std::min(askAtUs_, flight.atUs + std::min(askFirstUs << std::clamp(questions_ - 1, 0, 5), askUs));
      flight.passed = true;
    }
    raced_ = true; ballistics_.doubt();
    if (nearTo(from, to)) return;
    if (movement_ || (rest_ && restAtUs_) || now - looseAtUs_ < looseUs || now < fingerUntilUs_) return;
    ++here().of[Stay::strays];
    pull(to);
    // From where the mouse has just brought it, and to another spot than the last time: the same again and again is that spot (pulled_).
    if (now >= cameAtUs_ + soonUs || buttons_) return;  // cameAtUs_ may be a moment later than this look
    obeyedUs_ = 0;
    if ((strays_ += pulls_ == 1) >= straysUntil && !pulled_) own(Stay::taken);
  }
  // The application in front has a pointer of its own, or holds Windows'.
  void own(uint8_t why) {
    here().why |= why;
    strokesAsked_ = ownEndedAtUs_ && os_.nowUs() - ownEndedAtUs_ < relapsedUs ? std::min(strokesAsked_ * strokesMore, strokesMost) : strokesFirst;
    ownIn_ = front_; strokes_ = 0; strays_ = 0; pulled_ = false; pulls_ = 0; anchor_.reset(); unlearn();
  }
  // How far reports went under a program's hand is no rule for anything else: what was learned from it would throw the pointer from edge to
  // edge later.
  void unlearn() { trust_ = 0; ballistics_.forget(); }
  // A report has brought the pointer to its place, and nothing has taken it from there since the last one.
  void obeyed(uint64_t now) {
    if (now - looseAtUs_ < looseUs) return;  // what takes it away is not seen yet (strange)
    if (now - obeyedAtUs_ < soonUs) obeyedUs_ += now - obeyedAtUs_;
    obeyedAtUs_ = now; obeyedMostUs_ = std::max(obeyedMostUs_, obeyedUs_);
    if (obeyedUs_ >= obeyUs) { strays_ = 0; ballistics_.keep(); }
  }
  // Was that the first report in the air it can have been? Those before it are lost then: Windows takes them in their order.
  // One that nobody waits for any more has most likely come already, and one that something else has moved the pointer beside may never
  // come: the others come first, for that one taken for it would leave them waited for in vain. Where a game drops an injected place
  // that the history has all the same, the question goes on from where the pointer stood.
  bool landed(const Spot& from, const Spot& left) {
    for (const int turn : {0, 1, 2}) for (size_t i = 0; i < air_.size(); ++i) {
      if (turn != (waited(air_[i]) ? int(air_[i].passed) : 2)) continue;
      for (const Spot& start : {from, air_[i].asks && stood_ ? *stood_ : from}) if (fits(air_[i], start, left)) { land(i, start, left); return true; }
    }
    return false;
  }
  // Can a report have moved the pointer like this? How far it goes is not always known, but it goes its own way: from half as
  // far to twice as far, from a quarter to four times where nothing is known yet, and no farther than to an edge.
  bool fits(const Flight& flight, const Spot& from, const Spot& to) const {
    const double mx = double(to.x) - from.x, my = double(to.y) - from.y, way = std::hypot(flight.wx, flight.wy), most = trust_ > 0 ? 2 : 4;
    if (flight.asks) {
      const double scale = std::clamp((mx * flight.wx + my * flight.wy) / (way * way), 1.0 / 3, 3.0);
      return mx * flight.wx > 0 && my * flight.wy > 0 && std::abs(mx - flight.wx * scale) <= 1.2 && std::abs(my - flight.wy * scale) <= 1.2;
    }
    if (flight.sure && !mx && !my) return false;
    const bool edgeX = atEdge(to.x, room_.left, room_.right), edgeY = atEdge(to.y, room_.top, room_.bottom);
    if (way < 4 || edgeX || edgeY) {
      const auto may = [most](double moved, double w, bool edge) {
        const double least = edge || std::abs(w) < 4 ? 0 : w / most;
        return moved * w >= 0 && moved >= std::min(least, w * most) - 1.5 && moved <= std::max(least, w * most) + 1.5;
      };
      return may(mx, flight.wx, edgeX) && may(my, flight.wy, edgeY);
    }
    const double scale = std::clamp((mx * flight.wx + my * flight.wy) / (way * way), 1 / most, most);
    return std::hypot(mx - flight.wx * scale, my - flight.wy * scale) <= 2.5 + way * 0.02;
  }
  bool atEdge(int32_t at, int32_t low, int32_t high) const { return room_.valid() && (at <= low || at >= high - 1); }
  void land(size_t which, const Spot& from, const Spot& to) {
    const Flight flight = take(which);
    alive_ = alive_ || !flight.lost;  // one that was given up is no answer
    if (!movement_ && !flight.asks) obeyed(cameAtUs_);
    muteUntilUs_ = 0; mutedUs_ = muteUs; counts_.told += exact_;
    learn(flight, from, to);
  }
  // It has come. Nobody waited for it any more: the pointer is brought back (look).
  Flight take(size_t which) {
    const Flight flight = air_[which];
    for (size_t i = 0; i < which; ++i) counts_.silent += waited(air_[i]) && !air_[i].asks;
    air_.erase(air_.begin(), air_.begin() + ptrdiff_t(which) + 1);
    cameAtUs_ = os_.nowUs();
    counts_.lateUs = std::max(counts_.lateUs, uint32_t(std::min<uint64_t>(cameAtUs_ - flight.atUs, UINT32_MAX)));
    late_ = late_ || settled_;
    return flight;
  }
  void learn(const Flight& flight, const Spot& from, const Spot& to) {
    const int32_t mx = to.x - from.x, my = to.y - from.y;
    // At an edge the way was cut there: that says nothing of what Windows keeps, nor of how far a report goes.
    const bool edgeX = atEdge(to.x, room_.left, room_.right), edgeY = atEdge(to.y, room_.top, room_.bottom);
    const bool x = edgeX || keptX_.after(flight.wx, mx, ballistics_.exact()), y = edgeY || keptY_.after(flight.wy, my, ballistics_.exact());
    if (edgeX) keptX_ = {};
    if (edgeY) keptY_ = {};
    // Moved in another direction, somebody else moved it too: nothing is learned from that.
    const double size = std::hypot(flight.wx, flight.wy);
    trust_ = x && y ? std::max(trust_, size) : 0;
    const double along = (mx * flight.wx + my * flight.wy) / size, across = std::abs(mx * flight.wy - my * flight.wx) / size;
    if (flight.tells && !edgeX && !edgeY && along > 0 && across <= 2 + along * 0.02) ballistics_.learn(Ballistics::length(flight.wx, flight.wy), Ballistics::length(mx, my));
  }
  // The pointer stands where it was seen last. A report the history does not tell of (it was sent before that began to, or it
  // never does): one that may move nothing has come by then, and so has one that was to bring the pointer where it is now
  // and was not before. One that something else has moved the pointer beside is waited for no longer.
  void still(uint64_t now) {
    size_t first = 0;
    while (first < air_.size() && !waited(air_[first])) ++first;
    if (first == air_.size() || air_[first].asks) return;
    const Flight flight = air_[first];
    if (flight.passed && now - flight.atUs >= beforeUs) { air_[first].over = true; keptX_ = keptY_ = {}; unlearn(); return; }
    if (flight.told) return;
    const uint64_t longest = exact_ ? beforeUs : untoldUs;
    const bool nothing = !flight.sure && now - flight.atUs >= longest;
    size_t last = nothing ? first : air_.size();
    for (size_t i = first; i < air_.size() && !air_[i].told; ++i) if (air_[i].sure && now - air_[i].atUs >= longest && nearTo(*seen_, air_[i].goal) && !nearTo(air_[i].from, air_[i].goal)) last = i;
    if (last == air_.size()) { if (exact_ && now - std::max(flight.atUs, tellsAtUs_) >= beforeUs) { air_[first].over = true; keptX_ = keptY_ = {}; } return; }
    (void)take(last);
    if (last > first || !nothing || !keptX_.after(flight.wx, 0, ballistics_.exact()) || !keptY_.after(flight.wy, 0, ballistics_.exact())) keptX_ = keptY_ = {};
  }

  // For a button and the wheel: until the pointer is at its place. Answers what is missing when a report is late: that goes
  // along with theirs.
  Plan settle() {
    const uint64_t from = os_.nowUs();
    Plan rest;
    for (;;) {
      const auto step = settled_ && !awaited() ? Step::there : this->step(true);
      const uint64_t waited = os_.nowUs() - from;
      if (step == Step::there) break;
      if (step == Step::stuck) {
        // The mouse answers, and still the pointer does not come there: something else moves it. The button is this mouse's.
        if (tries_ >= tries && !movement_ && usable()) ++counts_.missed;
        break;
      }
      const bool late = step == Step::waits && alive_ && (waited >= 2 * behindLateUs || os_.nowUs() - awaited()->atUs >= behindLateUs);
      if (late && ((known() && !comes()) || waited >= buttonUs)) {
        ++counts_.missed;
        const Flight& last = air_.back();
        const Spot to = inside(*want_);
        if (!(to == last.goal)) rest = plan(to.x - last.goal.x, to.y - last.goal.y, last.keptX, last.keptY);
        break;
      }
      if (step != Step::sent && os_.pause) os_.pause(25);
    }
    counts_.slowestUs = std::max(counts_.slowestUs, uint32_t(std::min<uint64_t>(os_.nowUs() - from, UINT32_MAX)));
    return rest;
  }

  // Is it known how far the reports in the air go? One that did what was expected says so for ways up to twice as long.
  bool known() const { return ballistics_.exact() || std::all_of(air_.begin(), air_.end(), [this](const Flight& flight) { return flight.lost || flight.over || std::hypot(flight.wx, flight.wy) <= 2 * trust_; }); }
  bool listed() const { return !os_.listed || os_.listed(); }
  // Not before it has answered, and not again before it has answered anew where it was given up: it is asked once all of what
  // was on its way has come or never will (ask). Each that comes late is told, and the pointer brought back.
  // A game gets the mouse's movement and nothing else, whether it has answered or not: nobody there waits for that, and an
  // injected one may be dropped.
  bool usable() const { return device_ && (movement_ || !silent()); }
  bool silent() const { return works_ ? !alive_ : os_.nowUs() < muteUntilUs_; }
  // The mouse does not answer: the place is injected, and so is what comes for a while.
  void mute() {
    // Where the history says nothing and the mouse has not answered yet, one that comes after all is its answer.
    for (Flight& flight : air_) if (!std::exchange(works_ || alive_ ? flight.lost : flight.over, true)) ++counts_.silent;
    alive_ = false;
    muteUntilUs_ = os_.nowUs() + mutedUs_;
    mutedUs_ = std::min(mutedUs_ * 2, muteMostUs);
    inject();
    if (works_) (void)send({buttons_});  // from here on Windows gets the newest buttons only (alone)
  }
  // What is missing to the last place, without the mouse.
  void inject() {
    settled_ = true;
    if (movement_ || !want_ || !os_.put) return;
    ++here().of[Stay::injected]; os_.put(inside(*want_)); left(*want_);
  }

  // The pointer is on a spot nothing of ours brought it to.
  void pull(const Spot& at) {
    const uint64_t now = os_.nowUs();
    if (anchor_ && nearTo(at, *anchor_) && now - pulledAtUs_ <= freeAfterUs) ++pulls_;
    else { anchor_ = at; pulls_ = 1; }
    pulledAtUs_ = now;
    if (pulls_ < pullsUntil || pulled_) return;
    pulled_ = true; muteUntilUs_ = 0;  // that is why the mouse seemed not to answer
    if (obeyedMostUs_ < relapseUs && !buttons_) own(Stay::putBack);
  }
  // false: the client is not told yet, for the mouse may answer until then.
  bool look(uint64_t until = 0) {
    uint64_t now = os_.nowUs();
    const uint64_t passed = now - std::exchange(lookedAtUs_, now);
    // The whole PC stood still, and the mouse with it: that is no reason to give it up.
    if (passed > stoodUs) cameAtUs_ = now; else spend(passed);
    if (!settingsRead_ || now - settingsAtUs_ >= settingsUs) { settingsRead_ = true; settingsAtUs_ = now; if (os_.settings && ballistics_.use(os_.settings())) { trust_ = 0; keptX_ = keptY_ = {}; } }
    // Between two windows there is none for a moment.
    if (const Front front = os_.front ? os_.front() : Front{1}; front.window) enter(front, now);
    if (asked_ && !device_ && now - listedAtUs_ >= listedUs) { listedAtUs_ = now; device_ = listed(); }
    if (const Room room = os_.room ? os_.room() : Room{}; !(room == room_)) { room_ = room; roomAtUs_ = now; }
    const auto at = see();
    if (!at) return true;
    const bool went = stood_ && !(*at == *stood_);
    if (went) { here().of[Stay::pixels] += std::hypot(double(at->x) - stood_->x, double(at->y) - stood_->y); wentAtUs_ = now; }
    if (went || with(*at)) { handWay_ = 0; standsUs_ = 0; }
    else if (handWay_ >= handFrom && now - handAtUs_ < handUs) {
      if (!hidden_ && !kept_ && !pulled_) here().of[Stay::stood] += double(passed) / 100000;
      if (device_ && !movement_ && !awaited() && (standsUs_ += passed) >= standsUs) { standsUs_ = 0; own(Stay::still); }
    }
    stood_ = *at;
    ask(*at);
    now = os_.nowUs();  // what has been seen is not later than this
    if (pulled_) {
      // Movement goes on; the spot is left for good once the application no longer brings the pointer back.
      if (anchor_ && nearTo(*at, *anchor_)) pulledAtUs_ = now;
      else if (now - pulledAtUs_ > freeAfterUs) { pulled_ = false; pulls_ = 0; obeyedUs_ = obeyedMostUs_ = 0; anchor_.reset(); rest_.reset(); }
    } else if (rest_ && settled_ && now >= restAtUs_ + restUs && !comes() && !lags()) {
      const bool ours = std::exchange(late_, false) || (want_ && now - looseAtUs_ < looseUs);
      if (*at == *rest_) {
      } else if (ours) {
        // Back to the place after a report nobody waited for any more.
        if (usable()) settled_ = false; else inject();
      } else if (!nearTo(*at, *rest_)) {
        // Something else takes the pointer away. From where the mouse brought it, see() has seen that. An injected place may never
        // have been there, for some games drop those: that says nothing while the mouse may still give its first answer, nor where
        // there is no mouse yet and Windows' history has nothing of the place.
        if (restAtUs_ && now >= fingerUntilUs_ && !(device_ ? works_ && !alive_ && now < answerUntilUs_ : restGone_)) pull(*at);
        rest_ = *at;
      }
    }
    hidden_ = !(os_.shown ? os_.shown() : true);
    kept_ = room_.valid() && (room_.right - room_.left < tiny || room_.bottom - room_.top < tiny);
    // Reports may be late: a stroke is over once the pointer rests, too. One that has not begun begins where the pointer is then.
    if (movement_ && !strokeOn_) stroke(*at);
    else if (movement_ && now - std::max(looseAtUs_, wentAtUs_) >= strokeEndUs) {
      // One that an edge would have cut says nothing.
      if (const double way = std::hypot(meantX_, meantY_); owned() && way >= strokeLeast && !strokeCut_) {
        strokes_ = std::hypot(at->x - strokeFrom_.x - meantX_, at->y - strokeFrom_.y - meantY_) <= 2 + way * strokePart ? strokes_ + 1 : 0;
        if (strokes_ >= strokesAsked_) { ownIn_ = 0; ownEndedAtUs_ = now; }
      }
      stroke(*at);
    }
    const bool movement = hidden_ || kept_ || pulled_ || owned();
    if (movement != movement_) {
      movement_ = movement; movementAtUs_ = now; answerUntilUs_ = now + lostUs; settled_ = true; rest_.reset(); late_ = false; fine_ = {}; stroke(*at);
      std::erase_if(air_, [](const Flight& flight) { return !flight.asks; });
      ++counts_.switches;
    }
    if (!os_.tell) return true;
    if (device_ && !alive_ && now < until) return false;
    const Told next{movement_, *at, room_, device()};
    const bool turned = !told_ || (told_->movement != movement_ ? now - movementAtUs_ >= (movement_ ? hiddenUs : shownUs) : told_->device != next.device);
    const bool roomed = told_ && !movement_ && !told_->movement && !(told_->room == room_) && now - roomAtUs_ >= roomUs;
    if (say_ || turned || roomed) { say_ = false; told_ = next; os_.tell(next); }
    return true;
  }

  void stroke(const Spot& from) { meantX_ = meantY_ = 0; strokeFrom_ = from; strokeOn_ = strokeCut_ = false; }
  // The application in front has shown a pointer of its own.
  bool owned() const { return ownIn_ && front_ == ownIn_; }
  // The record of the window in front.
  Stay& here() { if (stays_.empty()) stays_.push_back({}); return stays_.back(); }
  void enter(const Front& front, uint64_t now) {
    front_ = front.window;
    if (here().window != front.window) {
      const auto known = std::find_if(stays_.begin(), stays_.end(), [&](const Stay& stay) { return stay.window == front.window; });
      if (known != stays_.end()) std::rotate(known, known + 1, stays_.end());
      else {
        if (stays_.size() >= staysKept) stays_.erase(std::max_element(stays_.begin(), stays_.end(), worthier));
        stays_.push_back({front.window});
      }
    }
    Stay& stay = here();
    stay.atUs = now; stay.full = stay.full || front.full;
    stay.speed = uint8_t(std::clamp(ballistics_.settings().speed, 0, 31) + (ballistics_.settings().enhanced ? 32 : 0));
  }
  static bool worthier(const Stay& a, const Stay& b) { return a.full != b.full ? a.full : a.of[Stay::front] > b.of[Stay::front]; }
  // The pointer is where the hand is, as near as a mouse can bring it: one count may be some pixels, and a hand that rests still trembles
  // by one.
  bool with(const Spot& at) const { const Spot to = want_ ? inside(*want_) : at; return !movement_ && std::max(std::abs(at.x - to.x), std::abs(at.y - to.y)) <= withHand; }
  // The client's mouse has moved.
  void hand(double x, double y) { if (const double way = std::hypot(x, y); way > 0) { handWay_ += way; handAtUs_ = os_.nowUs(); } }
  // So long it was as the last look found it.
  void spend(uint64_t us) {
    if (!on_) return;
    const double tenths = double(us) / 100000;
    Stay& stay = here();
    stay.of[Stay::front] += tenths;
    if (hidden_) stay.of[Stay::hidden] += tenths;
    if (kept_ || pulled_) stay.of[Stay::bound] += tenths;
    if (owned()) stay.of[Stay::own] += tenths;
  }

  Os os_;
  Ballistics ballistics_;
  Counts counts_;
  std::vector<Stay> stays_;  // the window in front is the last one
  // How far the client's mouse has gone since the pointer last moved or was with it, and when; for how long the pointer has stood still
  // then; and when it moved last.
  double handWay_ = 0;
  uint64_t handAtUs_ = 0, standsUs_ = 0, wentAtUs_ = 0;
  // asked_: the service has the USB mouse; device_: Windows has it too.
  // alive_: the mouse has moved the pointer; exact_: Windows' history says what has come, works_: it has ever done so; late_: a
  // report has come that nobody waited for any more.
  bool on_ = false, asked_ = false, device_ = false, alive_ = false, exact_ = false, works_ = false, late_ = false, movement_ = false, pulled_ = false, settled_ = true, settingsRead_ = false, say_ = false;
  bool restTold_ = false, restGone_ = false;  // the history has told of the place injected in rest_, or shows that a program has dropped it
  // Something else has moved the pointer and the history is not explained since: where the two came at once, it may end otherwise than the
  // pointer does (put in the middle of a movement: measured 2026-12-28), and nothing more comes.
  bool raced_ = false;
  bool hidden_ = false, kept_ = false;  // by the last look
  // The history stands still although the pointer goes; how many were on top in it when it was asked last; when it said something new,
  // when it said anything, and since when it tells.
  bool mum_ = false;
  size_t onTop_ = 0;
  uint64_t newsAtUs_ = 0, toldAtUs_ = 0, tellsAtUs_ = 0;
  // An application's own pointer: the window that has shown one (0: none), and what speaks for it. The stroke under way (strokeOn_): where the
  // pointer was as it began, how far Windows takes it from there, and whether that is beyond an edge. strokes_: those that say in a row that the pointer
  // is Windows' again; strokesAsked_: how many have to.
  uint64_t front_ = 1, ownIn_ = 0, ownEndedAtUs_ = 0, obeyedUs_ = 0, obeyedAtUs_ = 0, obeyedMostUs_ = relapseUs;
  int strays_ = 0, strokes_ = 0, strokesAsked_ = strokesFirst;
  bool strokeOn_ = false, strokeCut_ = false;
  double meantX_ = 0, meantY_ = 0;
  Spot strokeFrom_;
  std::optional<Spot> stood_;  // the pointer at the last look
  std::array<int32_t, 2> fine_{};  // of a fine wheel's steps, not a whole one yet: up and down, sideways
  // Pressed by the mouse; pressed by it and still down when it went; let go by it lately.
  uint8_t buttons_ = 0, orphans_ = 0, raised_ = 0;
  Kept keptX_, keptY_;
  int tries_ = 0, pulls_ = 0;
  int questions_ = 0;  // since the mouse was last taken for gone, or movement for places
  double trust_ = 0;  // the longest way of a report that did what was expected to a fraction of a pixel; 0: none, or the last did not
  // Movements that are on top in Windows' history and not found there: those the pointer's place has told of, and the others.
  size_t pending_ = 0, coming_ = 0;
  // movedAtUs_: since when the pointer is where the history does not have it; 0: it is not. behindAtUs_: since when it lags.
  // cameAtUs_: when the last report came. answerUntilUs_: so long the mouse's first answer may still come.
  uint64_t comingAtUs_ = 0, movedAtUs_ = 0, behindAtUs_ = 0, cameAtUs_ = 0, lookedAtUs_ = 0, askAtUs_ = 0, looseAtUs_ = 0;
  uint64_t raisedAtUs_ = 0, answerUntilUs_ = 0, muteUntilUs_ = 0, mutedUs_ = muteUs, listedAtUs_ = 0, settingsAtUs_ = 0, movementAtUs_ = 0, roomAtUs_ = 0, pulledAtUs_ = 0, restAtUs_ = 0, pressedAtUs_ = 0, fingerUntilUs_ = 0;
  Room room_;
  // The client's last place; where the pointer was left (restAtUs_: when a place was injected; 0: the mouse brought
  // it there); where an application puts it back; where Windows has it, by the last look, and where programs may still see it.
  std::optional<Spot> want_, rest_, anchor_, seen_;
  std::vector<Spot> behind_;
  std::vector<Flight> air_;  // reports on their way, the first one first
  std::vector<Spot> trail_;
  std::optional<Told> told_;
};

}  // namespace host::held
