// held_pointer.hpp against a model of Windows' pointer: the USB mouse's reports arrive after a while, become pixels by
// the user's speed and acceleration (fractions kept, another curve on a PC with another display scale), and stop at the
// room an application gives the pointer. Windows' history of the pointer behaves as measured on 2026-12-28 on Windows Server
// 2022 and 2025, and so does a PC whose processor is busy. Games that hide the cursor, keep it on a spot or put it back are
// played too.
// Nothing here touches this PC's pointer. Standard C++ only.
#include "held_pointer.hpp"

#include <deque>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace host::held;
namespace {
unsigned checks = 0;
void require(bool condition, const std::string& reason) { ++checks; if (!condition) throw std::runtime_error(reason); }

bool historyTells = true;  // for all of the test
void taken();

struct Windows {
  uint64_t now = 1'000'000;                                  // microseconds
  // Each question takes a moment, too.
  uint64_t told_ = 0;
  uint64_t clock() { return told_ = std::max(now, std::min(told_ + 1, now + 24)); }
  Room screen{0, 0, 2560, 1440}, room = screen;
  int32_t x = 1280, y = 720;
  double keptX = 0, keptY = 0;                               // the fractions Windows keeps
  bool enhanced = false; int speed = 10;
  double scale = 1;                                          // the display scale: 1.25 at 125 %
  bool toldScale = false;                                    // whether the Host can ask for it
  uint64_t delayUs = 450, jitterUs = 150, spikeUs = 0; int spikeEvery = 0;  // a spike: one report comes that much later
  uint64_t stallUntil = 0, apartUs = 0;                      // nothing arrives before; then so far apart
  uint64_t turnUs = 0; size_t perTurn = 2;                   // a busy PC: the driver gets its turn so often, and takes so many reports then
  std::function<uint64_t()> watcher; bool eats = false;      // a program that watches the mouse: how long it has each movement before the pointer moves; eats: it does not then
  bool shown = true, unplugged = false, deaf = false;        // deaf: Windows drops what the mouse says
  bool listed = true;                                        // Windows has taken the mouse up
  uint8_t buttons = 0; int wheel = 0, pan = 0;
  std::mt19937 random{7};
  struct OnWire { uint64_t at; Report report; uint64_t turn = 0; bool moved = false; };
  std::deque<OnWire> wire;
  // Windows' history of the pointer: where each movement left it, the newest first, the last 64. It has a report a moment before
  // the pointer moves. An injected place is mostly kept a pixel beside, and a movement that an edge held back as if there were
  // none.
  std::deque<Trail::Mark> past; std::mt19937 moment{5}; bool tells = historyTells;
  Windows() { for (uint32_t i = 0; i < 64; ++i) past.push_back({{x - int32_t(i % 9), y - int32_t(i / 3)}, 63 - i / 4}); }
  // Asked while it writes one, it finds nothing for a moment, or has it over the oldest already and does not count it. That is
  // over before the pointer moves.
  int writes = 0; bool nothing = false; uint64_t writtenAt = 0;
  void keep(const Spot& left) { past.push_front({left, uint32_t(now / 15625)}); if (past.size() > 65) past.pop_back(); writes = int(moment() % 4 == 0 ? 1 + moment() % 3 : 0); nothing = moment() % 2 == 0; writtenAt = now + 60; }
  void ask(const Trail::Mark& mark, std::vector<Trail::Mark>& out) {
    if (now >= writtenAt) writes = 0;
    const size_t newest = writes ? 1 : 0, end = std::min(past.size(), newest + 64);
    size_t i = tells ? newest : end;
    while (i < end && !(past[i].at == mark.at && (!mark.tick || past[i].tick == mark.tick))) ++i;
    out.assign(past.begin() + ptrdiff_t(i), past.begin() + ptrdiff_t(end));
    if (writes) { --writes; if (nothing) out.clear(); else if (!out.empty() && end == newest + 64) out.back() = past.front(); }
  }
  Trail trail{[this](const Trail::Mark& mark, std::vector<Trail::Mark>& out) { ask(mark, out); }};
  struct Press { uint8_t button; bool down; Spot at; uint64_t us; };
  std::vector<Press> presses;
  uint8_t down = 0;                                          // the buttons as programs see them, pressed by the mouse or injected
  std::vector<Press> changes;                                // of those
  void change(uint8_t bits, bool press) { for (int bit = 0; bit < 5; ++bit) if ((bits & (1 << bit)) && (down >> bit & 1) != press) { down ^= uint8_t(1 << bit); changes.push_back({uint8_t(1 << bit), press, at(), now}); } }
  // What the caller does with what is left to it.
  Do give(HeldPointer& p, const Event& e) {
    const Do what = p.event(e);
    if (what == Do::plain || what == Do::bare) {
      p.behind();
      if (what == Do::plain && e.place) inject(e.place->x, e.place->y);
      if (e.kind == Event::Kind::button) change(e.button, e.down);
    }
    return what;
  }
  std::vector<Told> told; std::vector<uint64_t> toldAt;
  int before = 1;                                            // the piece of the curve the last report was on
  long rawX = 0, rawY = 0, nudgedX = 0, nudgedY = 0;         // what a game that reads the mouse itself gets
  uint32_t reports = 0, puts = 0;
  double went = 0;                                           // the longest way of a report
  // A game: called every step, sees the pointer and may move it.
  std::function<void()> game;

  Spot before_; uint64_t showsAt = 0;                        // where programs see the pointer until then
  Spot at() const { return now < showsAt ? before_ : Spot{x, y}; }
  // SetCursorPos, also in the middle of a movement that programs do not see yet: that goes to its place all the same, now and then
  // from the new one, or it is gone and Windows' history lacks it (measured 12,000 times on 2026-12-28).
  long racedX = 0;                                           // what a game has seen twice that way, less what it has not seen
  void put(int32_t px, int32_t py) {
    if (now >= showsAt) { x = px; y = py; keep({px, py}); return; }
    const unsigned what = random() % 100; const Spot way{x - before_.x, y - before_.y};
    if (what < 84) racedX += before_.x - px; else if (what >= 97) racedX -= way.x;
    before_ = {px, py};
    if (what < 84) { keep({px, py}); return; }
    if (what < 97) { past.front().at = {px + way.x, py + way.y}; keep({px, py}); x = std::clamp(px + way.x, room.left, room.right - 1); y = std::clamp(py + way.y, room.top, room.bottom - 1); return; }
    past.front().at = {px, py}; x = px; y = py; showsAt = 0;
  }
  void inject(int32_t px, int32_t py) { x = px; y = py; showsAt = 0; keep({px + (px % 3 != 0), py}); }     // SendInput, absolute
  void clip(const Room& to) { room = to; showsAt = 0; x = std::clamp(x, room.left, room.right - 1); y = std::clamp(y, room.top, room.bottom - 1); }  // ClipCursor
  // Written from the measurement of 2026-12-28, apart from the servo's own table.
  static double piece(int n, double at) {
    static const double from[5] = {0, 0.430008, 1.25, 3.86, 40}, to[5] = {0, 1.07027, 4.14062, 18.9844, 443.75};
    return to[n - 1] + (to[n] - to[n - 1]) / (from[n] - from[n - 1]) * (at - from[n - 1]);
  }
  double factor(int32_t dx, int32_t dy) {
    if (!enhanced) { static const double plain[20] = {1.0 / 32, 1.0 / 16, .125, .25, .375, .5, .625, .75, .875, 1, 1.25, 1.5, 1.75, 2, 2.25, 2.5, 2.75, 3, 3.25, 3.5}; return plain[speed - 1]; }
    const double a = std::abs(dx), b = std::abs(dy), length = a > b ? a + b / 2 : b + a / 2, at = length / 3.5;
    const int own = at <= 0.430008 ? 1 : at <= 1.25 ? 2 : at <= 3.86 ? 3 : 4;
    const double way = own > before ? (piece(own, at) + piece(before, at)) / 2 : piece(own, at);
    before = own;
    return way * 0.8 * scale * speed / 10 / length;
  }
  // The movement of a report, which programs see at `shows`.
  void move(const Report& r, uint64_t shows) {
    if (!r.dx && !r.dy) return;
    const double f = factor(r.dx, r.dy);
    keptX += r.dx * f; keptY += r.dy * f;
    const int32_t mx = int32_t(keptX), my = int32_t(keptY);
    keptX -= mx; keptY -= my; went = std::max(went, std::hypot(double(mx), double(my)));
    keep({x + mx, y + my});
    if (eats) return;
    before_ = at(); showsAt = shows;
    x = std::clamp(x + mx, room.left, room.right - 1);
    y = std::clamp(y + my, room.top, room.bottom - 1);
  }
  // The rest of it.
  void apply(const Report& r) {
    ++reports; rawX += r.dx; rawY += r.dy;
    wheel += r.wheel; pan += r.pan;
    for (int bit = 0; bit < 5; ++bit) if ((r.buttons ^ buttons) & (1 << bit)) { presses.push_back({uint8_t(1 << bit), (r.buttons >> bit & 1) != 0, at(), now}); change(uint8_t(1 << bit), (r.buttons >> bit & 1) != 0); }
    buttons = r.buttons;
  }
  void pass(uint64_t us) {
    const uint64_t until = now + us;
    while (now < until) {
      now += std::min<uint64_t>(25, until - now);
      while (!wire.empty()) {
        // Windows has it 60 to 460 us before the pointer moves, now and then a millisecond. The next one waits for that.
        if (!wire.front().moved && wire.front().at <= now + 60 + (moment() % 40 == 0 ? 1000 : moment() % 400)) {
          OnWire& first = wire.front(); first.moved = true;
          if (first.report.dx || first.report.dy) first.at = std::max(first.at, now + 60) + (watcher ? watcher() : 0);
          move(first.report, first.at);
        }
        if (wire.front().at > now) break;
        const auto r = wire.front().report; wire.pop_front(); apply(r);
      }
      if (game) game();
    }
  }
  int question = 0, silent = 0;                              // the question of one look at the pointer that the history does not answer (1: the first)
  bool look(const Spot& place, std::vector<Spot>& has, size_t& on) {
    const bool answers = std::exchange(tells, tells && ++question != silent), known = trail.look(place, has, on);
    tells = answers;
    return known;
  }
  int sent = 0;
  bool report(const Report& r) {
    if (unplugged) return false;
    if (deaf) return true;
    if (r.alone && wire.size() > 2) wire.resize(2);          // what waits at the device is forgotten; two are with Windows already
    uint64_t delay = delayUs + (jitterUs ? random() % jitterUs : 0);
    if (spikeEvery && ++sent % spikeEvery == 0) delay += spikeUs;
    uint64_t due = now + delay;
    if (due < stallUntil) due = stallUntil;
    if (!wire.empty()) due = std::max(due, wire.back().at + (due <= std::max(stallUntil, wire.back().at) ? apartUs : 0));
    uint64_t turn = 0;
    if (turnUs) {
      // Two reads wait at the device; a third report waits there until the driver has had its turn. Two movements in a row would be joined there.
      turn = std::max(now / turnUs + 1, wire.empty() ? 0 : wire.back().turn);
      const auto in = [&] { return size_t(std::count_if(wire.begin(), wire.end(), [&](const OnWire& o) { return o.turn == turn; })); };
      if (in() >= perTurn) ++turn;
      due = turn * turnUs + in() * 60;
      const auto motion = [](const Report& a, const Report& b) { return a.buttons == b.buttons && !b.wheel && !b.pan && (b.dx || b.dy); };
      if (wire.size() > 2 && !r.whole && motion(wire.back().report, r) && motion(wire[wire.size() - 2].report, wire.back().report)) throw std::runtime_error("two movements wait at the device: they are joined there");
    }
    wire.push_back({due, r, turn});
    return true;
  }
  HeldPointer::Os os() {
    HeldPointer::Os os;
    os.at = [this] { question = 0; return std::optional<Spot>(at()); };
    os.trail = [this](const Spot& place, std::vector<Spot>& told, size_t& on) { return look(place, told, on); };
    os.room = [this] { return room; };
    os.shown = [this] { return shown; };
    os.settings = [this] { Settings s; s.enhanced = enhanced; s.speed = speed; s.dpi = toldScale ? 96 * scale : 96; return s; };
    os.nowUs = [this] { return clock(); };
    os.pause = [this](uint32_t us) { pass(us); };
    os.listed = [this] { return listed; };
    os.report = [this](const Report& r) { return report(r); };
    os.put = [this](const Spot& to) { ++puts; inject(to.x, to.y); };
    os.nudge = [this](int32_t dx, int32_t dy) { nudgedX += dx; nudgedY += dy; keep({x + dx, y + dy}); x = std::clamp(x + dx, room.left, room.right - 1); y = std::clamp(y + dy, room.top, room.bottom - 1); };
    os.lift = [this](uint8_t bits) { change(bits, false); };
    os.tell = [this](const Told& t) { told.push_back(t); toldAt.push_back(now); };
    return os;
  }
};
Event moveTo(int32_t x, int32_t y) { Event e; e.kind = Event::Kind::move; e.place = Spot{x, y}; return e; }
Event movement(int32_t dx, int32_t dy) { Event e; e.kind = Event::Kind::relative; e.dx = dx; e.dy = dy; return e; }
Event button(uint8_t which, bool down, std::optional<Spot> at = {}) { Event e; e.kind = Event::Kind::button; e.button = which; e.down = down; e.place = at; return e; }
Event turn(int32_t delta, std::optional<Spot> at = {}, bool horizontal = false) { Event e; e.kind = Event::Kind::wheel; e.delta = delta; e.place = at; e.horizontal = horizontal; return e; }
// The injector's loop between two events.
void wait(Windows& w, HeldPointer& p, uint64_t us) {
  const uint64_t until = w.now + us;
  while (w.now < until) { const uint32_t next = p.tick(); if (w.now < until) w.pass(std::min<uint64_t>(next, until - w.now)); }
}
// The error the mouse cannot do better than: half a step where one count is a pixel or more.
int32_t finest(const Windows& w) {
  const double step = w.enhanced ? 0.57 * w.speed / 10 * w.scale : w.speed <= 10 ? 0 : 1 + (w.speed - 10) * 0.25;
  return step <= 0.9 ? 0 : int32_t(std::ceil(step / 2));
}
// With pointer precision on a button waits longer for a late report until one of such a length has shown how far this PC's
// pointer goes.
bool seen(const Windows& w) { return !w.enhanced || w.went >= 1470; }
int32_t off(const Spot& a, const Spot& b) { return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y)); }
double quantile(std::vector<double> values, double q) { if (values.empty()) return 0; std::sort(values.begin(), values.end()); return values[size_t(q * double(values.size() - 1))]; }

// Every speed, with and without pointer precision, on PCs whose display scale is known and on ones where it is not.
void places() {
  for (const bool enhanced : {false, true}) for (const int speed : {1, 2, 4, 6, 9, 10, 11, 12, 14, 17, 20}) for (const double scale : {1.0, 1.25, 1.5, 0.8}) for (const bool toldScale : {true, false}) {
    if ((!enhanced && scale != 1.0) || (scale == 1.0 && !toldScale)) continue;
    Windows w; w.enhanced = enhanced; w.speed = speed; w.scale = scale; w.toldScale = toldScale;
    HeldPointer p(w.os()); p.hold(true, true);
    std::mt19937 random{uint32_t(speed * 31 + (enhanced ? 7 : 0))};
    std::vector<double> took; int32_t worst = 0; int beside = 0;
    const std::string which = std::string(enhanced ? "precision on" : "precision off") + ", speed " + std::to_string(speed) + ", scale " + std::to_string(scale) + (toldScale ? "" : " (not known)");
    for (int i = 0; i < 400; ++i) {
      const bool small = i % 2 == 0;
      const Spot now = w.at();
      const Spot to = w.screen.inside(small ? Spot{now.x + int32_t(random() % 41) - 20, now.y + int32_t(random() % 41) - 20} : Spot{int32_t(random() % 2560), int32_t(random() % 1440)});
      const uint64_t from = w.now;
      require(p.event(moveTo(to.x, to.y)) == Do::done, "a place was not taken: " + which);
      while (w.now - from < 12000 && off(w.at(), to) > finest(w)) wait(w, p, 100);
      took.push_back(double(w.now - from) / 1000);
      wait(w, p, 6000);
      worst = std::max(worst, off(w.at(), to));
      if (off(w.at(), to) > finest(w)) ++beside;
      require(!toldScale || !beside, "the pointer stayed " + std::to_string(worst) + " px away: " + which);
    }
    // Where the display scale is not known, the first places teach it.
    require(worst <= finest(w) + (toldScale ? 0 : 3) && beside <= (toldScale ? 0 : 4), "the pointer stayed " + std::to_string(worst) + " px away, " + std::to_string(beside) + " times: " + which);
    // One report for a short way, a second one for a long one; a slow pointer needs more for the whole screen.
    require(quantile(took, 0.5) <= 1.4 && quantile(took, 0.95) <= (!historyTells ? 5 : speed <= 2 || !toldScale ? 3.5 : 2.5), "the pointer took too long: median " + std::to_string(quantile(took, 0.5)) + " ms, 95 % " + std::to_string(quantile(took, 0.95)) + " ms: " + which);
    require(!p.movement() && p.counts().silent == 0, "the pointer's own way was taken for a game: " + which);
  }
}

// A hand's curve at 250 places a second: the pointer keeps up, and stops where the hand stops.
void curve() {
  for (const bool enhanced : {false, true}) for (const uint64_t spike : {uint64_t(0), uint64_t(7000), uint64_t(15000)}) {
    Windows w; w.enhanced = enhanced; w.spikeUs = spike; w.spikeEvery = 40;
    HeldPointer p(w.os()); p.hold(true, true);
    double t = 0; std::vector<double> behind; Spot last;
    for (int i = 0; i < 1000; ++i, t += 0.004) {
      const Spot to{int32_t(1280 + 900 * std::sin(t * 7)), int32_t(720 + 500 * std::sin(t * 9.3))};
      require(p.event(moveTo(to.x, to.y)) == Do::done, "a place was not taken");
      wait(w, p, 4000);
      behind.push_back(off(w.at(), to)); last = to;
    }
    wait(w, p, 30000);
    require(off(w.at(), last) == 0, "the pointer did not stop where the hand stopped");
    require(quantile(behind, 0.5) <= (enhanced ? 1 : 0), "the pointer runs behind the hand by " + std::to_string(quantile(behind, 0.5)) + " px in the middle");
    require(quantile(behind, 0.95) <= (spike > 7000 ? 90 : spike ? 40 : enhanced ? 3 : 0), "the pointer runs behind the hand by " + std::to_string(quantile(behind, 0.95)) + " px (95 %)");
    require(p.counts().switches == 0, "a drawn curve was taken for a game");
  }
}

// A click lands on its place, also straight after a jump, and a drag keeps the button down. Where a report comes late the
// click does not wait for it: it goes behind it with what is missing, and is a pixel beside its place at most.
void clicks() {
  unsigned beside = 0, behind = 0;
  for (const bool enhanced : {false, true}) for (const uint64_t apart : {uint64_t(0), uint64_t(60), uint64_t(400)}) for (const int every : {29, 13, 7, 5}) for (const uint64_t late : {uint64_t(0), uint64_t(1200), uint64_t(2500), uint64_t(5000), uint64_t(9000), uint64_t(14000), uint64_t(20000), uint64_t(28000), uint64_t(90000)}) {
    Windows w; w.enhanced = enhanced; w.spikeUs = late; w.spikeEvery = late ? every : 0; w.apartUs = apart;
    HeldPointer p(w.os()); p.hold(true, true);
    const int32_t most = late > 7000;
    const std::string which = "late " + std::to_string(late) + ", every " + std::to_string(every) + ", apart " + std::to_string(apart) + (enhanced ? ", precision on" : ", precision off");
    std::mt19937 random{3}; std::vector<double> waited; unsigned here = 0;
    for (int i = 0; i < 3; ++i) { (void)p.event(moveTo(300 + i * 400, 300 + i * 200)); wait(w, p, 5000 + late); }  // it knows this PC's pointer
    for (int i = 0; i < 300; ++i) {
      const Spot to{int32_t(random() % 2560), int32_t(random() % 1440)};
      const uint64_t from = w.now;
      const uint8_t button_ = uint8_t(1 << (i % 5));
      require(p.event(button(button_, true, to)) == Do::done, "a button was not taken");
      waited.push_back(double(w.now - from) / 1000);
      w.pass(2000 + late);
      const int32_t down = w.presses.empty() ? -1 : off(w.presses.back().at, to);
      require(down >= 0 && w.presses.back().down && w.presses.back().button == button_ && down <= most, "a button went down beside its place: " + std::to_string(down) + " px, " + which);
      require(p.event(button(button_, false, to)) == Do::done, "a button was not let go");
      w.pass(2000 + late);
      const int32_t up = off(w.presses.back().at, to);
      require(!w.presses.back().down && w.buttons == 0 && up <= most, "a button went up beside its place: " + std::to_string(up) + " px, " + which);
      here += (down != 0) + (up != 0);
      wait(w, p, 3000);
    }
    beside += here; behind += p.counts().missed;
    require((most || !p.counts().missed) && quantile(waited, 0.5) <= 2.5 && quantile(waited, 1) <= (late ? 11 : 5) && !w.puts, std::to_string(here) + " of 600 a pixel beside their place, a button waited for " + std::to_string(quantile(waited, 0.5)) + " / " + std::to_string(quantile(waited, 1)) + " ms, " + std::to_string(p.counts().missed) + " did not wait: " + which);
  }
  require(beside * 3 <= behind, std::to_string(beside) + " of " + std::to_string(behind) + " buttons that did not wait are a pixel beside their place");
  // A mouse that takes nothing any more although it is there: what it is told for a while is lost, then it is let be.
  Windows still; HeldPointer q(still.os()); q.hold(true, true);
  for (int i = 0; i < 40; ++i) { (void)q.event(moveTo(100 + i * 37, 100 + i * 23)); wait(still, q, 5000); }
  still.deaf = true; (void)still.give(q, moveTo(2000, 300)); wait(still, q, 3010000);
  require(still.at() == Spot{2000, 300} && still.give(q, button(1, true, Spot{1500, 200})) == Do::plain && still.at() == Spot{1500, 200} && still.down == 1, "nothing was brought to its place without a mouse that takes nothing any more");
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  (void)p.event(button(1, true, Spot{100, 100})); w.pass(1000);
  for (int i = 0; i < 100; ++i) { (void)p.event(moveTo(100 + i * 5, 100 + i * 3)); wait(w, p, 4000); require(w.buttons == 1, "a drag let go of its button"); }
  (void)p.event(button(1, false, Spot{595, 397})); w.pass(2000);
  require(w.presses.size() == 2 && w.presses[1].at == Spot{595, 397}, "a drag did not end at its place");
}

void wheels() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  require(p.event(turn(120, Spot{50, 60})) == Do::done && p.event(turn(-360)) == Do::done && p.event(turn(240, {}, true)) == Do::done, "a wheel's step was not taken");
  w.pass(3000);
  require(w.wheel == -2 && w.pan == 2 && w.at() == Spot{50, 60}, "the wheel's steps or their place are wrong");
  // A fine wheel: the mouse brings the pointer there, the step is the caller's.
  require(p.event(turn(30, Spot{250, 160})) == Do::bare && w.at() == Spot{250, 160} && p.event(turn(120 * 200)) == Do::plain, "a step this mouse cannot say was not left to the caller, at its place");
  for (int i = 0; i < 100; ++i) { (void)w.give(p, moveTo(250 + i * 9, 160 + i * 5)); (void)w.give(p, turn(i % 2 ? 15 : -15, Spot{250 + i * 9, 160 + i * 5})); wait(w, p, 4000); require(w.at() == Spot{250 + i * 9, 160 + i * 5}, "a fine wheel's step moved the pointer away"); }
  require(!w.puts && !p.movement(), "a fine wheel's place was injected");
}

// A game hides the cursor: movement goes on, the client is told, and told again with the place when it shows.
void hidden() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  require(w.told.size() == 1 && !w.told[0].movement && w.told[0].room == w.screen, "the client was not told how it stands");
  (void)p.event(moveTo(1000, 700)); wait(w, p, 5000);
  (void)p.event(button(2, true, Spot{1000, 700})); w.pass(1000);
  w.shown = false; const long before = w.rawX;
  // Places still on their way are movement now: nothing jumps, nothing is lost.
  for (int i = 1; i <= 10; ++i) { (void)p.event(moveTo(1000 + i * 6, 700)); wait(w, p, 4000); }
  w.pass(1000);
  require(w.rawX - before == 60 && w.buttons == 2, "movement was lost or a button let go when the cursor went");
  require(w.told.size() == 2 && w.told[1].movement, "the client was not told that the cursor is hidden");
  for (int i = 0; i < 50; ++i) { require(p.event(movement(3, -2)) == Do::done, "movement was not taken"); wait(w, p, 4000); }
  w.pass(1000);
  require(w.rawX - before == 210, "movement did not arrive as it was");
  require(p.event(button(2, false)) == Do::done, "a button without a place was not taken"); w.pass(1000);
  w.shown = true; w.put(333, 222); wait(w, p, 20000);
  require(w.buttons == 0 && w.told.size() == 3 && !w.told[2].movement && w.told[2].at == Spot{333, 222}, "the client was not told where the cursor came back");
  // A cursor that is gone for a moment only is no reason to change over.
  w.shown = false; wait(w, p, 10000); w.shown = true; wait(w, p, 50000);
  require(w.told.size() == 3, "a flicker of the cursor was told");
}

// A game with a cursor that shows and is put back to the middle at every frame: it must not spin.
void putBack() {
  for (unsigned round = 0; round < 40; ++round) for (const bool used : {false, true}) for (const uint64_t frameUs : {uint64_t(16667), uint64_t(6944), uint64_t(4170), uint64_t(4000), uint64_t(1000), uint64_t(100)}) {
    Windows w; w.random.seed(round); w.now += round * 777; HeldPointer p(w.os()); p.hold(true, true);
    // used: the mouse has answered well until the game begins.
    if (used) for (int i = 0; i < 40; ++i) { (void)p.event(moveTo(100 + i * 37, 100 + i * 23)); wait(w, p, 5000); }
    (void)p.event(moveTo(1280, 720)); wait(w, p, 20000);
    double turned = 0; uint64_t next = w.now;
    w.game = [&] { if (w.now >= next) { next = w.now + frameUs; turned += w.at().x - 1280; w.put(1280, 720); } };
    double asked = 0; int32_t x = 1280;
    for (int i = 0; i < 150 && !w.told.back().movement; ++i) { x += 4; asked += 4; (void)p.event(moveTo(x, 720)); wait(w, p, 4000); }
    require(w.told.back().movement, "a game that puts the pointer back was not seen, a frame of " + std::to_string(frameUs) + " us");
    require(w.now - w.toldAt.front() < 400000 && asked <= 4 * 60, "it took too long to see it");
    require(std::abs(turned) <= asked * 3 + 40, "the game spun: " + std::to_string(turned) + " px for " + std::to_string(asked));
    // From here on the client sends movement: one for one, once the last places have come.
    wait(w, p, 3000); const double from = turned + w.at().x - 1280; const long raw = w.rawX, raced = w.racedX; const uint32_t puts = w.puts;
    for (int i = 0; i < 400; ++i) { (void)p.event(movement(5, 0)); wait(w, p, 4000); require(w.told.back().movement, "the game was left although it still puts the pointer back, a frame of " + std::to_string(frameUs) + " us"); }
    wait(w, p, 40000);
    require(w.rawX - raw == 2000 && w.puts == puts && turned - from == 2000 + (w.racedX - raced), "movement did not reach the game one for one: " + std::to_string(w.rawX - raw) + ", " + std::to_string(turned - from) + ", " + std::to_string(w.racedX - raced) + " of it by Windows itself");
    // Its menu opens and the pointer is free again.
    w.game = {}; const size_t told = w.told.size();
    for (int i = 0; i < 200 && w.told.size() == told; ++i) { (void)p.event(movement(2, 1)); wait(w, p, 4000); }
    require(w.told.size() == told + 1 && !w.told.back().movement, "the client was not told that the pointer is free again");
    (void)p.event(moveTo(900, 500)); wait(w, p, 10000);
    require(w.at() == Spot{900, 500}, "places do not work after the game");
  }
}

// An application keeps the pointer in a part of the screen, or on a spot.
void rooms() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  w.clip({200, 100, 1000, 700}); wait(w, p, 60000);
  require(w.told.size() == 2 && w.told.back().room == w.room && !w.told.back().movement, "the client was not told the room of the pointer");
  (void)p.event(moveTo(1500, 50)); wait(w, p, 10000);
  require(w.at() == Spot{999, 100} && p.counts().silent == 0, "a place outside did not end at the edge");
  for (int i = 0; i < 20; ++i) { (void)p.event(moveTo(1500 + i, 50)); wait(w, p, 4000); }
  require(!p.movement() && w.told.size() == 2, "pushing against the edge was taken for a game");
  // Along the edges, and a click in each corner.
  for (int i = 0; i < 400; ++i) { const Spot to = i < 100 ? Spot{200 + i * 8, 100} : i < 200 ? Spot{999, 100 + (i - 100) * 6} : i < 300 ? Spot{999 - (i - 200) * 8, 699} : Spot{200, 699 - (i - 300) * 6}; const uint64_t from = w.now; (void)p.event(moveTo(to.x, to.y)); wait(w, p, 4000); require(w.at() == to && w.now - from <= 4100, "the pointer did not go along the edge"); }
  for (const Spot to : {Spot{200, 100}, Spot{999, 100}, Spot{999, 699}, Spot{200, 699}}) for (const bool down : {true, false}) { const uint64_t from = w.now; require(p.event(button(1, down, to)) == Do::done && w.now - from <= 5000, "a click in a corner waited"); w.pass(1000); require(w.presses.back().at == to, "a click in a corner is beside its place"); }
  require(p.counts().silent == 0 && !w.puts, "a report at an edge was taken for one that did not come");
  w.clip({500, 400, 501, 401}); wait(w, p, 60000);
  require(w.told.back().movement, "a pointer kept on a spot was not told");
  const long before = w.rawX; (void)p.event(movement(40, 0)); w.pass(2000);
  require(w.rawX - before == 40, "a game that keeps the pointer on a spot got no movement");
  w.room = w.screen; wait(w, p, 60000);
  require(!w.told.back().movement && w.told.back().room == w.screen, "the freed pointer was not told");
}

// The USB mouse is not there (yet), or goes away.
void without() {
  Windows w; HeldPointer p(w.os());
  require(p.event(moveTo(5, 5)) == Do::plain, "an input was taken while nobody holds the mouse");
  p.hold(true, false);
  // Bursts and ordinary spacing: injected positions need a moment, and that is no game.
  for (int i = 0; i < 50; ++i) { require(p.event(moveTo(1280 + i, 720)) == Do::plain, "a place was taken without a mouse"); if (i % 5 == 4) { w.inject(1280 + i, 720); wait(w, p, 4000); } }
  require(!p.movement() && p.event(button(1, true, Spot{1329, 720})) == Do::plain && p.event(turn(120, Spot{1329, 720})) == Do::plain, "an ordinary session's input was not left alone");
  // The mouse comes while a button is down: it goes up the way it went down.
  p.hold(true, true);
  require(w.give(p, button(1, false, Spot{1329, 720})) != Do::done && w.at() == Spot{1329, 720}, "a button went up another way than it went down, or beside its place");
  require(p.event(button(1, true, Spot{1329, 720})) == Do::done, "the mouse was not used"); w.pass(1000);
  require(w.buttons == 1, "the button is not down");
  w.shown = false; wait(w, p, 40000);
  p.hold(true, false); w.pass(1000);
  require(w.buttons == 0, "the mouse went and kept its button down");
  // Without it a hidden cursor's places are movement, and buttons go where the pointer is.
  w.nudgedX = 0; (void)p.event(moveTo(1329, 720)); require(p.event(moveTo(1339, 720)) == Do::done && w.nudgedX == 10, "movement without the mouse was lost");
  require(p.event(button(1, true, Spot{1339, 720})) == Do::bare, "a button moved the pointer of a game");
  // The mouse goes in the middle of a way: the rest of it is injected.
  Windows half; HeldPointer h(half.os()); h.hold(true, true); wait(half, h, 3000); half.delayUs = 5000; const Spot start = half.at();
  (void)h.event(moveTo(300, 200)); wait(half, h, 1000); require(half.at() == start, "the report came too soon for this");
  h.hold(true, false); require(half.at() == Spot{300, 200} && !h.device(), "the pointer stayed on the way when the mouse went");
  // A mouse that takes nothing any more is left at once.
  Windows gone; HeldPointer q(gone.os()); q.hold(true, true); wait(gone, q, 3000); gone.unplugged = true;
  require(q.event(moveTo(10, 10)) == Do::plain && !q.device() && q.event(button(1, true, Spot{10, 10})) == Do::plain, "input went to a mouse that is gone");
}

// Windows drops what the mouse says: places are injected meanwhile, and the mouse is used once it is heard. Where the history says
// nothing it is tried again and again, with a short wait each time.
void deaf() {
  for (const bool enhanced : {false, true}) {
    Windows w; w.enhanced = enhanced; w.deaf = true; HeldPointer p(w.os()); p.hold(true, true);
    std::mt19937 random{11}; int worst = 0, plain = 0; double longest = 0;
    const auto send = [&](const Event& e) { const uint64_t from = w.now; const Do what = p.event(e); longest = std::max(longest, double(w.now - from) / 1000); if (what == Do::plain) { ++plain; if (e.place) w.inject(e.place->x, e.place->y); if (e.kind == Event::Kind::button) w.presses.push_back({e.button, e.down, w.at(), w.now}); } return what; };
    for (int i = 0; i < 120; ++i) { const Spot to{int32_t(random() % 2560), int32_t(random() % 1440)}; (void)send(moveTo(to.x, to.y)); wait(w, p, 45000); worst = std::max(worst, off(w.at(), to)); }
    require(worst == 0 && !p.movement() && w.told.size() == 1 && w.told[0].device == !historyTells, "the pointer stood still with a mouse Windows does not hear");
    require(historyTells ? plain == 120 && !w.puts && !longest && p.counts().reports <= 7 : plain > 90 && w.puts >= 1 && w.puts <= 7, std::to_string(plain) + " places were left to the caller, " + std::to_string(w.puts) + " injected later, " + std::to_string(p.counts().reports) + " reports to a mouse Windows does not hear");
    for (int i = 0; i < 6; ++i) { const Spot to{int32_t(random() % 2560), int32_t(random() % 1440)}; (void)send(button(1, true, to)); w.pass(1000); require(w.presses.back().down && w.presses.back().at == to, "a click beside its place with a mouse Windows does not hear"); (void)send(button(1, false, to)); w.pass(400000); }
    require(longest <= (historyTells ? 0 : 42), "a click waited for " + std::to_string(longest) + " ms");
    // It hears it again: within the time the mouse is let be, it goes through the mouse as before.
    w.deaf = false; const uint32_t before = w.reports;
    for (int i = 0; i < 200; ++i) { const Spot to{int32_t(random() % 2560), int32_t(random() % 1440)}; (void)send(moveTo(to.x, to.y)); wait(w, p, 100000); worst = std::max(worst, off(w.at(), to)); }
    require(worst == 0 && w.reports > before + 50 && !p.movement() && p.device() && w.told.back().device, "the mouse was not used again");
  }
}

// A mouse that has just been plugged in: its driver reads it, and Windows has not taken it up. Nothing at all goes to it, so
// nothing is lost: not a movement, not a click where the pointer stands.
void starting() {
  Windows w; w.listed = false; w.deaf = true; HeldPointer p(w.os()); p.hold(true, true);
  require(!p.device() && w.told.size() == 1, "a mouse Windows has not taken up counts as there");
  for (int i = 0; i < 100; ++i) {
    require(p.event(moveTo(500 + i, 400)) == Do::plain && p.event(button(1, i % 2 == 0, Spot{500 + i, 400})) == Do::plain && p.event(movement(3, 0)) == Do::plain && p.event(turn(120)) == Do::plain, "an input went to a mouse Windows has not taken up");
    w.inject(500 + i, 400); wait(w, p, 4000);
  }
  require(w.reports == 0 && p.counts().reports == 0 && w.told.size() == 1 && !p.movement(), "something went to a mouse Windows has not taken up");
  w.listed = true; w.deaf = false; wait(w, p, 30000);
  require(p.device() && w.told.size() == 2, "the mouse was not used once Windows had it, or the client not told");
  require(p.event(button(1, true, w.at())) == Do::done, "the click did not go to the mouse"); w.pass(1000);
  require(w.buttons == 1 && w.presses.size() == 1, "the click was lost");
}

// A click and the key behind it, come at once after a pause of the network: the key goes in when the click is over.
void order() {
  for (const bool enhanced : {false, true}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true);
    for (int i = 0; i < 50; ++i) {
      const Spot to{100 + i * 40, 100 + i * 20};
      (void)p.event(button(1, true, to)); (void)p.event(button(1, false, to));
      const uint64_t from = w.now; p.behind();
      require(w.presses.size() == size_t(i + 1) * 2 && w.buttons == 0 && w.now - from <= 2100, "a key overtook the click before it");
      const uint64_t still = w.now; p.behind();
      require(w.now == still, "a key waited although nothing was on its way");
      wait(w, p, 5000);
    }
    (void)p.event(turn(120)); p.behind();
    require(w.wheel == 1, "a key overtook the wheel before it");
    (void)p.event(moveTo(500, 500)); const uint64_t from = w.now; p.behind();
    require(w.now == from, "a key waited for a movement");
    (void)p.event(button(1, true, Spot{500, 500})); w.pass(3000); p.hold(false, false); p.behind();
    require(w.buttons == 0, "what came after the hold overtook its last button");
  }
}

// Every report as late as the one before it, on a PC that is busy all the time. The pointer stands at its place in the end,
// and no button goes down or up more than two pixels beside it: it does not wait, and one report cannot say a long way to
// the pixel with pointer precision on.
void slow() {
  for (const bool enhanced : {false, true}) for (const bool warm : {false, true}) for (const bool small : {false, true}) for (const uint64_t late : {uint64_t(6000), uint64_t(12000), uint64_t(18000), uint64_t(25000), uint64_t(35000), uint64_t(43000), uint64_t(55000), uint64_t(90000)}) {
    Windows w; w.enhanced = enhanced; if (!warm) { w.delayUs = late; w.jitterUs = late / 20; } HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = "every report " + std::to_string(late / 1000) + " ms late, " + (warm ? "after a while" : "from the start") + (small ? ", short ways" : ", long ways") + (enhanced ? ", precision on" : ", precision off");
    if (warm) for (int i = 0; i < 40; ++i) { (void)w.give(p, moveTo(100 + i * 37, 100 + i * 23)); wait(w, p, 5000); }
    w.delayUs = late; w.jitterUs = late / 20;
    std::mt19937 random{uint32_t(late)};
    const auto somewhere = [&] { const Spot now = w.at(); return w.screen.inside(small ? Spot{now.x + int32_t(random() % 61) - 30, now.y + int32_t(random() % 61) - 30} : Spot{int32_t(random() % 2560), int32_t(random() % 1440)}); };
    // Places: a hand that stops now and then.
    for (int i = 0; i < 40; ++i) {
      Spot to; for (int n = int(random() % 4); n >= 0; --n) { to = somewhere(); (void)w.give(p, moveTo(to.x, to.y)); wait(w, p, 4000); }
      wait(w, p, 400000);
      require(off(w.at(), to) == 0, "the pointer rests " + std::to_string(off(w.at(), to)) + " px beside its place: " + which);
    }
    // Clicks and drags.
    for (int i = 0; i < 40; ++i) {
      const Spot from = somewhere(); const size_t before = w.changes.size(); const uint64_t at = w.now;
      (void)w.give(p, button(1, true, from));
      require(w.now - at <= 62000, "a button waited " + std::to_string((w.now - at) / 1000) + " ms: " + which);
      wait(w, p, 150000);
      require(w.changes.size() == before + 1 && w.changes.back().down && off(w.changes.back().at, from) <= (enhanced ? 2 : 1), "a button went down " + (w.changes.size() == before ? "not at all" : std::to_string(off(w.changes.back().at, from)) + " px beside its place") + ": " + which);
      const Spot to = i % 2 ? from : somewhere();
      if (i % 2 == 0) for (int n = 0; n < 5; ++n) { (void)w.give(p, moveTo(from.x + (to.x - from.x) * n / 5, from.y + (to.y - from.y) * n / 5)); wait(w, p, 4000); }
      (void)w.give(p, button(1, false, to));
      wait(w, p, 300000);
      require(w.changes.size() == before + 2 && !w.changes.back().down && off(w.changes.back().at, to) <= (enhanced ? 2 : 1) && !w.down && !w.buttons, "a button went up " + std::to_string(off(w.changes.back().at, to)) + " px beside its place, " + std::to_string(w.changes.size() - before) + " changes: " + which);
    }
    require(!p.movement() && p.counts().switches == 0, "a slow mouse was taken for a game: " + which);
  }
}

// Nothing arrives for a while, then all of it: a click and a drop in it are at their places all the same, to two pixels, and
// the pointer stands at its place afterwards.
void stalls() {
  for (const bool enhanced : {false, true}) for (const uint64_t apart : {uint64_t(0), uint64_t(60), uint64_t(400), uint64_t(3000)}) for (const uint64_t stall : {uint64_t(10000), uint64_t(25000), uint64_t(33000), uint64_t(45000), uint64_t(52000), uint64_t(70000), uint64_t(110000), uint64_t(180000), uint64_t(300000)}) for (const int what : {0, 1, 2, 3}) {
    Windows w; w.enhanced = enhanced; w.apartUs = apart; HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = "a stall of " + std::to_string(stall / 1000) + " ms, then " + std::to_string(apart) + " us apart" + (enhanced ? ", precision on" : ", precision off") + ", case " + std::to_string(what);
    std::mt19937 random{uint32_t(stall + apart)};
    for (int round = 0; round < 6; ++round) {
      for (int i = 0; i < 20; ++i) { (void)w.give(p, moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
      const Spot from{400 + int32_t(random() % 600), 300 + int32_t(random() % 300)}, to{from.x + 100 + int32_t(random() % 500), from.y + 50 + int32_t(random() % 300)};
      const size_t before = w.changes.size();
      if (what >= 2) { (void)w.give(p, button(1, true, from)); wait(w, p, 20000); require(w.changes.size() == before + 1 && w.changes.back().at == from, "the press before it: " + which); }
      const auto beside = [&](const Spot& a, const Spot& b) { return off(a, b) <= (enhanced ? 2 : 1); };
      w.stallUntil = w.now + stall;
      // 0: it rests. 1: a click. 2: a drop right behind the last movement. 3: a drop somewhat later.
      for (int n = 1; n <= 4; ++n) { (void)w.give(p, moveTo(from.x + (to.x - from.x) * n / 4, from.y + (to.y - from.y) * n / 4)); wait(w, p, 4000); }
      if (what == 1) { (void)w.give(p, button(1, true, to)); wait(w, p, 30000); (void)w.give(p, button(1, false, to)); }
      if (what == 3) wait(w, p, 40000);
      if (what >= 2) (void)w.give(p, button(1, false, to));
      wait(w, p, stall + 400000);
      if (what) require(w.changes.size() == before + 2 && w.changes[before].down && beside(w.changes[before].at, what == 1 ? to : from) && !w.changes[before + 1].down && beside(w.changes[before + 1].at, to) && !w.down && !w.buttons,
        std::string(what == 1 ? "a click" : "a drop") + " in it was " + std::to_string(w.changes.size() == before + 2 ? std::max(off(w.changes[before].at, what == 1 ? to : from), off(w.changes[before + 1].at, to)) : -1) + " px beside its place, " + std::to_string(w.changes.size() - before) + " changes: " + which);
      require(w.at() == to, "the pointer rests " + std::to_string(off(w.at(), to)) + " px beside its place: " + which);
    }
    require(!p.movement() && p.counts().switches == 0, "it was taken for a game: " + which);
  }
}

// A PC whose processor is busy with other programs: the driver gets its turn every so often, and takes two reports then. No
// button waits for such a turn: each comes one turn later at most than if nothing but buttons were sent, to two pixels at its
// place (one with pointer precision off) and in its order.
// The mouse does all of it: a game that takes nothing else would stand still.
void busy() {
  for (const bool enhanced : {false, true}) for (const uint64_t turn : {uint64_t(17000), uint64_t(31000), uint64_t(94000), uint64_t(187000)}) for (const int pace : {1, 3, 12}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = "a turn every " + std::to_string(turn / 1000) + " ms, " + std::to_string(pace) + " px a step" + (enhanced ? ", precision on" : ", precision off");
    for (int i = 0; i < 20; ++i) { (void)p.event(moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
    w.turnUs = turn;
    struct Asked { bool down; Spot at; uint64_t us, alone; }; std::vector<Asked> asked; uint64_t last = 0; int in = 0;
    std::mt19937 random{uint32_t(turn + unsigned(pace))}; Spot hand{1000, 600}; int wayX = 1, wayY = 1; bool down = false;
    for (int i = 0; i < 1500; ++i) {
      if (random() % 40 == 0) wayX = int(random() % 3) - 1;
      if (random() % 40 == 0) wayY = int(random() % 3) - 1;
      hand = Spot{std::clamp(hand.x + wayX * pace, 10, 2549), std::clamp(hand.y + wayY * pace, 10, 1429)};
      const uint64_t from = w.now; const bool press = random() % (down ? 20 : 60) == 0;
      if (press) {
        const uint64_t next = std::max(w.now / turn + 1, last + (in == 2));
        in = next == last ? in + 1 : 1; last = next;
        down = !down; asked.push_back({down, hand, w.now, next * turn});
        require(p.event(button(1, down, hand)) == Do::done, "a button was not the mouse's: " + which);
      } else require(p.event(moveTo(hand.x, hand.y)) == Do::done, "a place was not the mouse's: " + which);
      require(w.now - from <= 9200, "the next input waited " + std::to_string(w.now - from) + " us: " + which);
      wait(w, p, 4000);
    }
    wait(w, p, turn * 6 + 20000);
    require(w.changes.size() == asked.size(), std::to_string(asked.size() - w.changes.size()) + " of " + std::to_string(asked.size()) + " buttons were lost: " + which);
    int32_t most = 0;
    for (size_t i = 0; i < asked.size(); ++i) {
      require(w.changes[i].down == asked[i].down, "the buttons came in another order: " + which);
      most = std::max(most, off(w.changes[i].at, asked[i].at));
      require(w.changes[i].us <= asked[i].alone + turn + 200, "a button came after " + std::to_string(double(w.changes[i].us - asked[i].us) / double(turn)) + " turns, alone after " + std::to_string(double(asked[i].alone - asked[i].us) / double(turn)) + ": " + which);
    }
    require(most <= (enhanced ? 2 : 1), "a button is " + std::to_string(most) + " px beside its place: " + which);
    require(off(w.at(), hand) == 0 && !w.puts && !p.counts().silent && !p.movement() && !p.counts().switches, "the pointer rests " + std::to_string(off(w.at(), hand)) + " px beside its place, " + std::to_string(w.puts) + " places injected, " + std::to_string(p.counts().silent) + " reports given up: " + which);
  }
}

// The same with more clicks than the driver takes: they wait in a row, longer and longer, and still none is lost, comes before
// another or lands beside its place, and nothing else is brought in between.
void overload() {
  for (const bool enhanced : {false, true}) for (const uint64_t turn : {uint64_t(187000), uint64_t(374000)}) for (const uint64_t gap : {uint64_t(20000), uint64_t(60000), uint64_t(250000)}) for (const size_t perTurn : {size_t(1), size_t(2)}) {
    Windows w; w.enhanced = enhanced; w.perTurn = perTurn; HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = std::to_string(perTurn) + " every " + std::to_string(turn / 1000) + " ms, a button every " + std::to_string(gap / 1000) + (enhanced ? ", precision on" : ", precision off");
    for (int i = 0; i < 20; ++i) { (void)p.event(moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
    w.turnUs = turn; std::mt19937 random{uint32_t(turn + gap)}; std::vector<Spot> places;
    for (int i = 0; i < 40; ++i) {
      places.push_back({int32_t(random() % 2560), int32_t(random() % 1440)});
      for (const bool down : {true, false}) { const uint64_t from = w.now; const bool known = seen(w); require(p.event(button(1, down, places.back())) == Do::done && w.now - from <= (known ? 8600 : 62000), "a button was not the mouse's, or waited: " + which); wait(w, p, gap); }
    }
    for (int i = 0; i < 400 && !w.wire.empty(); ++i) wait(w, p, 100000);
    wait(w, p, 1000000);
    require(w.changes.size() == 80, std::to_string(w.changes.size()) + " of 80 buttons came: " + which);
    int32_t most = 0;
    for (size_t i = 0; i < 80; ++i) { require(w.changes[i].down == (i % 2 == 0), "the buttons came in another order: " + which); most = std::max(most, off(w.changes[i].at, places[i / 2])); }
    require(most <= (enhanced ? 2 : 1) && off(w.at(), places.back()) == 0, "a button is " + std::to_string(most) + " px beside its place, the pointer rests " + std::to_string(off(w.at(), places.back())) + " px beside: " + which);
    require(!w.puts && !p.counts().silent && !p.movement() && p.device(), std::to_string(w.puts) + " places injected, " + std::to_string(p.counts().silent) + " reports given up: " + which);
  }
}

// The mouse is asked before anything goes to it. On a PC that is busy from the start its answer takes a while: until then every
// place and button is the caller's, at once. Then the mouse has them, and nothing is lost, doubled or beside its place on the
// way over. A mouse that is there and never answers costs nobody a moment.
void asked() {
  for (const bool enhanced : {false, true}) for (const uint64_t turn : {uint64_t(0), uint64_t(17000), uint64_t(94000), uint64_t(187000), uint64_t(600000)}) for (unsigned seed = 1; seed <= 12; ++seed) {
    Windows w; w.enhanced = enhanced; w.turnUs = turn; w.perTurn = 1 + seed % 2; w.now += seed * 40000; HeldPointer p(w.os());
    const std::string which = "a turn every " + std::to_string(turn / 1000) + " ms, " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off");
    const uint64_t begun = w.now; p.hold(true, true);
    require(w.now - begun <= 2100 && w.told.size() == 1 && (turn || w.told[0].device), "the first answer was waited for, or not told: " + which);
    std::mt19937 random{seed}; Spot hand = w.at(); bool down = false; unsigned given = 0; struct Pressed { bool down; Spot at; }; std::vector<Pressed> buttons;
    for (int i = 0; i < 600; ++i) {
      hand = w.screen.inside(random() % 50 ? Spot{hand.x + int32_t(random() % 25) - 14, hand.y + int32_t(random() % 25) - 14} : Spot{int32_t(random() % 2560), int32_t(random() % 1440)});
      const uint64_t from = w.now; const bool press = random() % 30 == 0, known = seen(w);
      if (press) { down = !down; buttons.push_back({down, hand}); }
      given += w.give(p, press ? button(1, down, hand) : moveTo(hand.x, hand.y)) != Do::done;
      require(w.now - from <= (!turn ? 5000 : known ? 9200 : 62000), "an input waited " + std::to_string(w.now - from) + " us: " + which);
      wait(w, p, 4000);
    }
    for (int i = 0; i < 400 && !w.wire.empty(); ++i) wait(w, p, 100000);
    wait(w, p, turn * 3 + 20000);
    require(p.device() && w.told.back().device && w.told.size() <= 2 && !p.movement() && !w.puts && !p.counts().silent, "the mouse was not used, or taken for one that does not answer: " + which);
    require(given <= turn * 2 / 4000 + 8, std::to_string(given) + " inputs did not go through the mouse: " + which);
    require(w.changes.size() == buttons.size(), std::to_string(w.changes.size()) + " of " + std::to_string(buttons.size()) + " buttons came: " + which);
    for (size_t i = 0; i < buttons.size(); ++i) require(w.changes[i].down == buttons[i].down && off(w.changes[i].at, buttons[i].at) <= (enhanced ? 2 : 1), "button " + std::to_string(i) + " for " + std::to_string(buttons[i].at.x) + "," + std::to_string(buttons[i].at.y) + " came in another order or " + std::to_string(off(w.changes[i].at, buttons[i].at)) + " px beside its place: " + which);
    require(off(w.at(), hand) == 0, "the pointer rests " + std::to_string(off(w.at(), hand)) + " px beside its place: " + which);
  }
  Windows w; w.deaf = true; HeldPointer p(w.os()); p.hold(true, true);
  std::mt19937 random{5}; Spot hand{1200, 700};
  const auto drawn = [&](int times) { for (int i = 0; i < times; ++i) { hand = w.screen.inside({hand.x + int32_t(random() % 9) - 5, hand.y + int32_t(random() % 9) - 5}); const uint64_t from = w.now; require(w.give(p, i % 40 ? moveTo(hand.x, hand.y) : button(1, i % 80 == 0, hand)) == Do::plain && w.now == from && w.at() == hand, "somebody waited for a mouse that does not answer"); wait(w, p, 4000); } };
  drawn(2560);
  require(p.counts().reports <= 12 && w.told.size() == 1 && !w.told[0].device && w.down == 0, "a mouse that does not answer was taken for one that does, or asked " + std::to_string(p.counts().reports) + " times in ten seconds");
  // Somebody else moves the pointer just as the mouse would have: that costs a moment once.
  w.put(w.at().x - 3, w.at().y - 3); wait(w, p, 4000);
  for (int i = 0; i < 300; ++i) { hand = w.screen.inside({hand.x + 2, hand.y + 1}); (void)w.give(p, moveTo(hand.x, hand.y)); wait(w, p, 4000); }
  wait(w, p, 3100000); require(w.at() == hand && !p.device() && !p.movement(), "the pointer stood still behind a mouse that does not answer"); drawn(500);
}

// Nobody has told the Host how far this PC's pointer goes, and its reports are late from the start: a button waits until that has
// been seen instead of going down far beside its place.
void unknownWay() {
  for (const double scale : {0.8, 1.25, 1.5}) for (const uint64_t late : {uint64_t(9000), uint64_t(12000), uint64_t(16000)}) for (unsigned seed = 1; seed <= 6; ++seed) {
    Windows w; w.enhanced = true; w.scale = scale; w.delayUs = late; w.jitterUs = 500; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 60000);
    const std::string which = "scale " + std::to_string(scale) + ", reports " + std::to_string(late / 1000) + " ms late, " + std::to_string(seed);
    std::mt19937 random{seed};
    for (int i = 0; i < 12; ++i) {
      const Spot to{200 + int32_t(random() % 2100), 200 + int32_t(random() % 1000)};
      for (const bool down : {true, false}) { const uint64_t from = w.now; require(p.event(button(1, down, to)) == Do::done && w.now - from <= 62000, "a button was not the mouse's, or waited: " + which); wait(w, p, 100000); }
      require(w.changes.size() == size_t(i * 2 + 2) && off(w.changes[size_t(i * 2)].at, to) <= (i < 2 ? 40 : 3), "click " + std::to_string(i) + " is " + std::to_string(off(w.changes[size_t(i * 2)].at, to)) + " px beside its place: " + which);
    }
  }
}

// Windows takes nothing for longer than anyone waits. The user goes on without the mouse: every place and button is the caller's
// from then on, at once. What Windows still had of before comes later, one by one, and is no reason to use the mouse again
// between two of them; it is asked anew.
void standstill() {
  for (const bool enhanced : {false, true}) for (const uint64_t apart : {uint64_t(60), uint64_t(40000), uint64_t(200000)}) for (unsigned seed = 1; seed <= 8; ++seed) {
    Windows w; w.enhanced = enhanced; w.apartUs = apart; HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = "reports " + std::to_string(apart) + " us apart after it, " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off");
    for (int i = 0; i < 20; ++i) { (void)w.give(p, moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
    std::mt19937 random{seed}; const auto somewhere = [&] { return Spot{100 + int32_t(random() % 2300), 100 + int32_t(random() % 1200)}; };
    const uint64_t begun = w.now; w.stallUntil = begun + 3000000 + random() % 600000;
    // A drag that never got off and an impatient hand's clicks, then nothing for a while.
    (void)w.give(p, moveTo(700, 500)); wait(w, p, 20000); (void)w.give(p, button(1, true, Spot{700, 500})); (void)w.give(p, button(1, false, Spot{900, 640}));
    for (int i = 0; i < 6; ++i) { wait(w, p, 100000); (void)w.give(p, button(1, true, Spot{900, 640})); (void)w.give(p, button(1, false, Spot{900, 640})); }
    wait(w, p, begun + 3020000 - w.now);
    require(!p.device() && w.puts, "a mouse that has not come for three seconds is still waited for: " + which);
    // The user's clicks go down at their places meanwhile, whoever does it and whatever still comes.
    const auto mine = [&] { std::vector<Windows::Press> out; for (const auto& change : w.changes) if (change.button == 4) out.push_back(change); return out; };
    for (int i = 0; i < 60; ++i) {
      const Spot to = somewhere(); const uint64_t from = w.now; const bool waits = !w.wire.empty();
      const Do what = w.give(p, button(4, true, to));
      require(!(waits && what == Do::done && !p.device()) && w.now - from <= 8600, "the mouse was used again before it had answered, or a button waited: " + which);
      for (int k = 0; k < 400 && mine().size() < size_t(i * 2 + 1); ++k) wait(w, p, 12000);
      const auto now = mine();
      require(now.size() == size_t(i * 2 + 1) && now.back().down && off(now.back().at, to) <= (enhanced ? 2 : 1), "click " + std::to_string(i) + " after the standstill " + (now.size() == size_t(i * 2 + 1) ? "is " + std::to_string(off(now.back().at, to)) + " px beside its place" : "did not come") + ": " + which);
      (void)w.give(p, button(4, false, to)); wait(w, p, 13000);
    }
    // Of the clicks of before one may still come, for Windows had it already. The others do not, and none is left hanging.
    wait(w, p, 7500000);
    require(!w.down && !w.buttons && w.changes.size() - mine().size() <= 2, "a button of before stayed down, or came once more: " + which);
    require(p.device() && !p.movement(), "the mouse was not taken again after the standstill: " + which);
    const Spot to = somewhere(); (void)w.give(p, moveTo(to.x, to.y)); wait(w, p, 20000); require(w.at() == to && !w.down, "places do not work after the standstill: " + which);
  }
  // The whole PC stands still, and this with it. Then everything goes on: a click of just before is at its place, and nobody has
  // given up the mouse.
  for (const uint64_t still : {uint64_t(400000), uint64_t(5000000), uint64_t(90000000)}) {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 30000);
    w.stallUntil = w.now + still; (void)w.give(p, moveTo(700, 500)); (void)w.give(p, button(1, true, Spot{705, 505})); w.pass(w.stallUntil - w.now - 2000);
    wait(w, p, 30000); (void)w.give(p, button(1, false, Spot{705, 505})); wait(w, p, 30000);
    require(!w.puts && !p.counts().silent && p.device() && w.changes.size() == 2 && w.changes[0].at == Spot{705, 505} && w.at() == Spot{705, 505}, "a PC that stood still for " + std::to_string(still / 1000) + " ms cost a click or the mouse");
  }
}

// The history does not answer, for more has come than it keeps, while a report has been on its way for long already: that is no
// silent mouse, and nobody gives it up.
void unread() {
  for (const uint64_t late : {uint64_t(90000), uint64_t(400000), uint64_t(2500000)}) for (unsigned seed = 1; seed <= 20; ++seed) {
    Windows w; HeldPointer p(w.os()); p.hold(true, true);
    for (int i = 0; i < 20; ++i) { (void)w.give(p, moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
    w.stallUntil = w.now + late + 10000; (void)w.give(p, moveTo(900, 500)); wait(w, p, late + seed * 23);
    w.silent = 1; (void)p.tick(); w.silent = 0; wait(w, p, 30000);
    require(!w.puts && !p.counts().silent && p.device() && w.told.size() == 1 && w.at() == Spot{900, 500}, "a look without an answer cost the mouse, " + std::to_string(late / 1000) + " ms after the report, " + std::to_string(seed));
  }
  // Just as it comes, while a button waits for it: nobody has seen yet how far this PC's pointer goes.
  for (unsigned seed = 1; seed <= 40; ++seed) {
    Windows w; w.enhanced = true; w.scale = 1.25; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 30000);
    w.stallUntil = w.now + 90000 + seed * 23; (void)w.give(p, moveTo(700, 500)); wait(w, p, 60000);
    w.silent = 2; (void)w.give(p, button(1, true, Spot{700, 500})); w.silent = 0; wait(w, p, 30000);
    require(!w.puts && p.device() && w.down == 1, "a look without an answer as a report came cost the mouse, " + std::to_string(seed));
  }
}

// The mouse goes with a report on its way, and is back a moment later: it is used again.
void back() {
  for (const bool enhanced : {false, true}) for (const bool pressed : {false, true}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 30000);
    w.stallUntil = w.now + 50000; (void)w.give(p, moveTo(700, 500)); if (pressed) (void)w.give(p, button(1, true, Spot{705, 505}));
    w.wire.clear(); w.unplugged = true; p.hold(true, false);
    (void)w.give(p, moveTo(710, 510)); if (pressed) (void)w.give(p, button(1, false, Spot{710, 510})); wait(w, p, 300000);
    require(!p.device() && w.at() == Spot{710, 510} && !w.down, "without the mouse the pointer is not at its place, or a button stayed down");
    w.unplugged = false; p.hold(true, true); wait(w, p, 30000);
    require(p.device() && w.told.back().device, "the mouse was not used again after it had gone in the middle of a way");
    const uint32_t before = w.reports; (void)w.give(p, button(1, true, Spot{900, 640})); w.pass(1000);
    require(w.reports > before && w.changes.back().down && w.changes.back().at == Spot{900, 640}, "a click after that is not the mouse's, or beside its place");
  }
}

// A mouse is given up in the middle of a drag. The button comes up when the user lets go of it, not when the mouse is heard again:
// also after the end of the lock, and when everything is let go of.
void dropped() {
  for (const int how : {0, 1, 2}) {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 30000);
    (void)w.give(p, button(1, true, Spot{700, 500})); wait(w, p, 20000); require(w.down == 1, "the drag did not begin");
    w.stallUntil = w.now + 8000000; (void)w.give(p, moveTo(900, 500)); wait(w, p, 3100000); require(!p.device() && w.down == 1, "the mouse was not given up, or the button came up with that");
    if (how == 1) p.hold(false, true);
    if (how == 2) p.letGo(); else (void)w.give(p, button(1, false, Spot{900, 640}));
    require(!w.down && (how == 2 || w.changes.back().at == Spot{900, 640}), "a button of a mouse that was given up stayed down, or came up beside its place: " + std::to_string(how));
    wait(w, p, 8000000); if (how == 1) for (int i = 0; i < 100; ++i) w.pass(20000);
    require(!w.down && !w.buttons && w.changes.size() == 2, "that button went down again: " + std::to_string(how));
  }
}

// Locked again in a game that keeps the pointer on one pixel, where the history has nothing: the movement is the mouse's from the
// first on, as at the first lock.
void again() {
  for (const bool first : {true, false}) {
    Windows w; HeldPointer p(w.os());
    if (!first) { p.hold(true, true); for (int i = 0; i < 20; ++i) { (void)w.give(p, moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); } p.hold(false, true); }
    w.clip({1280, 720, 1281, 721}); for (int i = 0; i < 80; ++i) w.keep({1290 + i % 7, 725});
    p.hold(true, true); const long raw = w.rawX;
    for (int i = 0; i < 100; ++i) { require(w.give(p, movement(5, 0)) == Do::done, std::string("movement was not the mouse's, ") + (first ? "first" : "second") + " lock"); wait(w, p, 4000); }
    require(w.rawX - raw == 500 && p.movement() && p.device(), "movement was lost, or not told: " + std::to_string(w.rawX - raw));
  }
}

// A program that watches the mouse has each movement before the pointer moves, and takes its time, always or now and then. The
// pointer goes to its place all the same and never beyond it, and a click behind it is not kept waiting.
void watched() {
  for (const bool enhanced : {false, true}) for (const uint64_t takes : {uint64_t(300), uint64_t(1200), uint64_t(2500), uint64_t(6000), uint64_t(15000), uint64_t(40000), uint64_t(250000)}) for (const bool always : {true, false}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true);
    const std::string which = "a program that takes " + std::to_string(takes) + " us, " + (always ? "always" : "now and then") + (enhanced ? ", precision on" : ", precision off");
    std::mt19937 random{uint32_t(takes + always)};
    w.watcher = [&] { return always || random() % 12 == 0 ? takes : uint64_t(0); };
    const uint64_t rest = takes * 4 + 8000;
    for (int i = 0; i < 60; ++i) {
      const Spot from = w.at(), to{int32_t(random() % 2560), int32_t(random() % 1440)}; int32_t beyond = 0;
      w.game = [&] { const Spot now = w.at(); beyond = std::max({beyond, std::min(from.x, to.x) - now.x, now.x - std::max(from.x, to.x), std::min(from.y, to.y) - now.y, now.y - std::max(from.y, to.y)}); };
      require(p.event(moveTo(to.x, to.y)) == Do::done, "a place was not the mouse's: " + which); wait(w, p, rest); w.game = {};
      require(off(w.at(), to) == 0 && beyond <= 3, "the pointer rests " + std::to_string(off(w.at(), to)) + " px beside its place and was " + std::to_string(beyond) + " px beyond it: " + which);
    }
    // A hand's curve, and a drag along it.
    size_t changes = w.changes.size(); double t = 0; Spot to;
    for (int i = 0; i < 400; ++i, t += 0.004) {
      to = {int32_t(1280 + 900 * std::sin(t * 7)), int32_t(720 + 500 * std::sin(t * 9.3))};
      if (i == 100 || i == 300) require(p.event(button(1, i == 100, to)) == Do::done, "a button was not the mouse's: " + which); else (void)p.event(moveTo(to.x, to.y));
      wait(w, p, 4000);
    }
    wait(w, p, rest);
    require(off(w.at(), to) == 0 && w.changes.size() == changes + 2 && !w.down, "the pointer did not stop where the hand stopped, or a button was lost: " + which);
    unsigned beside = 0; std::vector<double> waited;
    for (int i = 0; i < 60; ++i) {
      const Spot place{int32_t(random() % 2560), int32_t(random() % 1440)}; changes = w.changes.size();
      if (i % 3 == 0) { (void)p.event(moveTo(int32_t(random() % 2560), int32_t(random() % 1440))); wait(w, p, 1000); }
      const uint64_t from = w.now; require(p.event(button(1, true, place)) == Do::done && p.event(button(1, false, place)) == Do::done, "a click was not the mouse's: " + which); waited.push_back(double(w.now - from) / 1000);
      wait(w, p, rest);
      require(w.changes.size() == changes + 2 && w.changes[changes].down && !w.changes[changes + 1].down, "a click was lost: " + which);
      const int32_t most = std::max(off(w.changes[changes].at, place), off(w.changes[changes + 1].at, place)); beside += most > 0;
      require(most <= (takes > 6000 ? 1 : 0), "a click is " + std::to_string(most) + " px beside its place: " + which);
    }
    require(quantile(waited, 1) <= 18, "a click waited " + std::to_string(quantile(waited, 1)) + " ms: " + which);
    require(!p.movement() && !w.puts && !p.counts().silent && !p.counts().switches, "it was taken for a game (" + std::to_string(p.counts().switches) + " changes), or for a mouse that does not answer (" + std::to_string(w.puts) + " places injected, " + std::to_string(p.counts().silent) + " reports given up): " + which);
  }
  // It keeps the movements from the pointer for a while.
  for (const bool enhanced : {false, true}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true);
    for (int i = 0; i < 20; ++i) { (void)p.event(moveTo(300 + i * 37, 200 + i * 23)); wait(w, p, 5000); }
    const Spot still = w.at(); w.eats = true; const uint32_t reports = p.counts().reports;
    for (int i = 0; i < 500; ++i) { require(p.event(moveTo(1100 + i, 700)) == Do::done, "a place was not the mouse's"); wait(w, p, 4000); }
    require(w.at() == still && p.counts().reports - reports <= 12, std::to_string(p.counts().reports - reports) + " reports against a program that lets no movement through");
    w.eats = false;
    for (int i = 0; i < 300; ++i) { (void)p.event(moveTo(1500 + i, 800)); wait(w, p, 4000); }
    require(w.at() == Spot{1799, 800} && !p.movement() && !w.puts, "the pointer did not go on once movements came through again");
    require(p.event(button(1, true, Spot{900, 300})) == Do::done, "a click was not the mouse's"); w.pass(2000);
    require(w.buttons == 1 && w.presses.back().at == Spot{900, 300}, "a click beside its place once movements came through again");
  }
}

// Windows' history on its own: every movement is told once, in its order, or counted, whatever lies between two looks: the
// same places again and again, several within one tick, movements that an edge held back, more than it keeps.
void history() {
  std::mt19937 random{17}; unsigned looks = 0, wrong = 0, said = 0;
  for (int round = 0; round < 600; ++round) {
    const unsigned spots = 1 + random() % 6, inTick = 1 + random() % 12, burst = 1 + random() % (round % 10 == 9 ? 90 : 12), held = random() % 5;
    std::vector<Trail::Mark> all; Spot pointer;
    Trail trail([&](const Trail::Mark& mark, std::vector<Trail::Mark>& out) {
      out.clear(); const size_t oldest = all.size() > 64 ? all.size() - 64 : 0; size_t i = all.size();
      while (i > oldest && !(all[i - 1].at == mark.at && (!mark.tick || all[i - 1].tick == mark.tick))) --i;
      for (; i > oldest; --i) out.push_back(all[i - 1]);
    });
    std::vector<Spot> told; size_t on = 0, known = 0, counted = 0; bool goes = false;
    for (int step = 0; step < 300; ++step) {
      for (unsigned n = random() % (burst + 1); n > 0; --n) {
        pointer = {int32_t(random() % spots), 0};
        all.push_back({random() % 10 < held ? Spot{pointer.x, 5 + int32_t(random() % 3)} : pointer, uint32_t(1 + all.size() / inTick)});
      }
      ++looks;
      // Mostly by the pointer's place, now and then by that of another movement.
      const Spot place = goes && random() % 4 == 0 && all.size() > 8 ? all[all.size() - 1 - random() % 8].at : pointer;
      if (!trail.look(place, told, on)) { require(!goes || all.size() - known > Trail::most - Trail::common, "it did not know what had come"); goes = false; continue; }
      ++said;
      // The first time it only begins: what is there is old.
      if (!goes) { goes = true; known = all.size() - on; counted = all.size(); continue; }
      bool right = known + told.size() + on == all.size() && all.size() >= counted;
      for (size_t i = 0; right && i < told.size(); ++i) right = all[known + i].at == told[i];
      if (!right) { ++wrong; known = all.size() - on; } else known += told.size();
      counted = all.size();
    }
  }
  require(!wrong, std::to_string(wrong) + " of " + std::to_string(looks) + " looks told or counted a movement wrong");
  require(said * 5 >= looks * 4, "it could tell only " + std::to_string(said) + " of " + std::to_string(looks) + " times, with bursts of more than it keeps");
}

// A Windows whose history says nothing: everything goes by the pointer's place.
void blind() {
  historyTells = false;
  try {
    places(); curve(); wheels(); hidden(); rooms(); without(); deaf(); starting(); order(); taken();
    // The mouse is let be for longer and longer, for it does not answer. Then a game puts the pointer back: that is why nothing was
    // seen of it. Movement goes through the mouse at once.
    Windows w; HeldPointer p(w.os()); p.hold(true, true); w.deaf = true;
    for (int i = 0; i < 400; ++i) { (void)w.give(p, moveTo(400 + i, 300)); wait(w, p, 4000); }
    w.deaf = false; uint64_t next = w.now; w.game = [&] { if (w.now >= next) { next = w.now + 6944; w.put(1280, 720); } };
    for (int i = 0; i < 150 && !w.told.back().movement; ++i) { (void)w.give(p, moveTo(1280 + i * 4, 720)); wait(w, p, 4000); }
    require(w.told.back().movement, "a game was not seen where the history says nothing"); wait(w, p, 3000);
    const long raw = w.rawX; for (int i = 0; i < 100; ++i) { (void)w.give(p, movement(5, 0)); wait(w, p, 4000); }
    require(w.rawX - raw == 500, "movement did not go through the mouse although a game was seen: " + std::to_string(w.rawX - raw));
  } catch (...) { historyTells = true; throw; }
  historyTells = true;
}

// The mouse goes while one of its buttons is down, or right behind the report that let it go: it does not stay down.
void taken() {
  for (const bool on : {true, false}) {
    // Still held: the release, which is the caller's now, ends the drag at its place.
    Windows w; HeldPointer p(w.os()); p.hold(true, true);
    (void)w.give(p, button(1, true, Spot{100, 100})); wait(w, p, 3000);
    if (!on) p.hold(false, true);
    w.unplugged = true; w.wire.clear(); p.hold(on, false);
    for (int i = 0; i < 10; ++i) { (void)w.give(p, moveTo(110 + i, 100)); wait(w, p, 4000); }
    require(w.down == 1, "the drag ended with the mouse");
    require(w.give(p, button(1, false, Spot{300, 200})) == Do::plain && !w.down && w.changes.back().at == Spot{300, 200}, "the drag did not end at its place");
    // Nobody lets it go: everything is let go of.
    Windows gone; HeldPointer q(gone.os()); q.hold(true, true);
    (void)gone.give(q, button(2, true, Spot{100, 100})); wait(gone, q, 3000);
    gone.unplugged = true; gone.wire.clear(); q.hold(on, false);
    require(gone.down == 2, "the button came up by itself"); q.letGo(); require(!gone.down, "a button stayed down when everything was let go of");
    // Let go, and the report lost with the mouse.
    Windows lost; HeldPointer r(lost.os()); r.hold(true, true);
    (void)lost.give(r, button(1, true, Spot{100, 100})); wait(lost, r, 3000);
    if (!on) r.hold(false, true);
    (void)lost.give(r, button(1, false, Spot{100, 100})); lost.wire.clear(); lost.unplugged = true; wait(lost, r, 40000);
    require(lost.down == 1, "the report was not lost"); r.hold(on, false); require(!lost.down, "a button whose release was lost with the mouse stayed down");
  }
}

// The end of the hold lets go of everything.
void ends() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  (void)p.event(button(1, true, Spot{10, 10})); (void)p.event(button(2, true, Spot{10, 10})); w.pass(1000);
  require(w.buttons == 3 && p.holdsButtons(), "two buttons are not down");
  // The user ends it in the middle of a drag: it goes on, and each button comes up by its own release, at its place.
  p.hold(false, true); w.pass(1000);
  require(w.buttons == 3 && !p.on() && p.holdsButtons() && p.event(moveTo(1, 1)) == Do::plain, "the end of the hold ended the drag");
  require(p.event(button(4, true, Spot{70, 80})) == Do::plain && p.event(button(4, false, Spot{70, 80})) == Do::plain, "a button of after the hold went to the mouse");
  require(p.event(button(1, false, Spot{70, 80})) == Do::done, "a held button's release was left to the caller"); w.pass(1000);
  require(w.buttons == 2 && !w.presses.back().down && w.presses.back().at == Spot{70, 80}, "a held button did not come up at its place");
  require(p.event(button(1, false, Spot{70, 80})) == Do::plain, "a second release went to the mouse");
  // Held again meanwhile it is still the mouse's; the end of everything lets go.
  p.hold(true, true); require(p.event(button(2, false)) == Do::done, "a button was forgotten between two holds"); w.pass(1000);
  require(w.buttons == 0 && !p.holdsButtons(), "a button stayed down");
  (void)p.event(button(8, true, Spot{10, 10})); w.pass(1000); p.hold(false, true); p.hold(false, false); w.pass(1000);
  require(w.buttons == 0, "the end left a button down");
  p.hold(true, true); (void)p.event(button(4, true, Spot{20, 20})); w.pass(1000); p.letGo(); p.letGo(); w.pass(1000);
  require(w.buttons == 0 && p.on(), "letting go did not let go");
  const size_t told = w.told.size(); p.again(); require(w.told.size() == told + 1, "the client was not told again");
  p.hold(false, true); p.again(); require(w.told.size() == told + 1, "something was told after the end");
}

void bytes() {
  require(reportBytes({5, -2, 300, -1, 2}) == std::array<uint8_t, 7>{5, 0xFE, 0xFF, 0x2C, 0x01, 0xFF, 2}, "a report's bytes are wrong");
  require(reportBytes({0, 99999, -99999, 999, -999}) == std::array<uint8_t, 7>{0, 0xFF, 0x7F, 0x01, 0x80, 127, uint8_t(-127)}, "a report out of reach was not cut");
  // The numbers measured on Windows on 2026-12-28: a report's length, the one before it, the pixels.
  for (const auto& [before, length, pixels] : std::vector<std::array<double, 3>>{{100, 1, 0.57}, {100, 8, 8.02}, {100, 100, 247.5}, {1, 100, 152.2}, {3, 100, 166.3}, {8, 100, 187.6}, {2, 8, 7.22}, {1, 8, 6.3}, {16, 300, 785}, {12, 16, 20.2}}) {
    Ballistics b; b.use({}); (void)b.sent(before);
    require(std::abs(b.pixels(length) - pixels) <= pixels * 0.01 + 0.05, "a report of " + std::to_string(length) + " after one of " + std::to_string(before) + " goes " + std::to_string(b.pixels(length)) + " px");
    require(std::abs(b.counts(b.pixels(length)) - length) <= length * 0.005 + 0.02, "the way back from pixels is wrong");
  }
}
}  // namespace

int main() {
  try {
    bytes(); places(); curve(); clicks(); wheels(); hidden(); putBack(); rooms(); without(); deaf(); starting(); order(); slow(); stalls(); busy(); overload(); asked(); unknownWay(); standstill(); unread(); back(); dropped(); again(); watched(); history(); taken(); ends(); blind();
    std::cout << "held pointer: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "held pointer test failed: " << error.what() << "\n";
    return 1;
  }
}
