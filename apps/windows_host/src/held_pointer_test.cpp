// held_pointer.hpp against a model of Windows' pointer: the USB mouse's reports arrive after a while, become pixels by
// the user's speed and acceleration (fractions kept, another curve on a PC with another display scale), and stop at the
// room an application gives the pointer. Windows' history of the pointer behaves as measured on 2026-12-28 on Windows Server
// 2022 and 2025, and so does a PC whose processor is busy. Games that hide the cursor, keep it on a spot or put it back are
// played too, and so are games that drop what a program injects, and games with a pointer of their own.
// Nothing here touches this PC's pointer. Standard C++ only.
#include "held_pointer.hpp"

#include <deque>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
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
  bool frozen = false;                                       // nothing new gets into it
  uint32_t stamp = 0;                                        // the time what is injected carries; 0: now
  void keep(const Spot& left) { if (frozen) return; past.push_front({left, stamp ? stamp : uint32_t(now / 15625)}); if (past.size() > 65) past.pop_back(); writes = int(moment() % 4 == 0 ? 1 + moment() % 3 : 0); nothing = moment() % 2 == 0; writtenAt = now + 60; }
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
      if (e.kind == Event::Kind::button) { injected += what == Do::bare || !e.place; if (!drops) change(e.button, e.down); }
      if (e.kind == Event::Kind::wheel || e.kind == Event::Kind::relative) ++injected;
      if (e.kind == Event::Kind::relative && !drops) shove(e.dx, e.dy);
    }
    return what;
  }
  std::vector<Told> told; std::vector<uint64_t> toldAt;
  int before = 1;                                            // the piece of the curve the last report was on
  long rawX = 0, rawY = 0, nudgedX = 0, nudgedY = 0;         // what a game that reads the mouse itself gets
  uint32_t reports = 0, puts = 0, injected = 0;              // injected: the caller's too
  bool drops = false, written = false;                       // a game that drops what a program injects of the mouse, without a word; written: Windows' history has it all the same
  uint64_t front = 1; bool full = false;                     // the window in front, and whether it fills the screen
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
  void inject(int32_t px, int32_t py) { ++injected; if (drops) { if (written) keep({px + (px % 3 != 0), py}); return; } x = px; y = py; showsAt = 0; keep({px + (px % 3 != 0), py}); }     // SendInput, absolute
  void shove(int32_t dx, int32_t dy) { showsAt = 0; keep({x + dx, y + dy}); x = std::clamp(x + dx, room.left, room.right - 1); y = std::clamp(y + dy, room.top, room.bottom - 1); }  // SendInput, movement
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
    os.front = [this] { return Front{front, full}; };
    os.settings = [this] { Settings s; s.enhanced = enhanced; s.speed = speed; s.dpi = toldScale ? 96 * scale : 96; return s; };
    os.nowUs = [this] { return clock(); };
    os.pause = [this](uint32_t us) { pass(us); };
    os.listed = [this] { return listed; };
    os.report = [this](const Report& r) { return report(r); };
    os.put = [this](const Spot& to) { ++puts; inject(to.x, to.y); };
    os.nudge = [this](int32_t dx, int32_t dy) { ++injected; if (drops) return; nudgedX += dx; nudgedY += dy; shove(dx, dy); };
    os.lift = [this](uint8_t bits) { ++injected; if (!drops) change(bits, false); };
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
// The client at the other end: its own pointer goes with the hand, and it sends the place, or what the mouse says once it has been told
// that movement is wanted (a millisecond later). A step of the hand each 4 ms.
struct Client {
  Windows& w; HeldPointer& p;
  double x, y; bool movement = false; size_t heard = 0; Room room; int turns = 0; uint64_t movedUs = 0, sinceUs = 0;
  Client(Windows& windows, HeldPointer& pointer) : w(windows), p(pointer), x(windows.at().x), y(windows.at().y), room(windows.screen) {}
  void listen() {
    for (; heard < w.told.size() && w.toldAt[heard] + 1000 <= w.now; ++heard) {
      const Told& now = w.told[heard]; room = now.room;
      if (now.movement == movement) continue;
      if (now.movement) sinceUs = w.now; else { movedUs += w.now - sinceUs; x = now.at.x; y = now.at.y; }
      movement = now.movement; ++turns;
    }
  }
  uint64_t movementUs() const { return movedUs + (movement ? w.now - sinceUs : 0); }
  Spot place() const { return {int32_t(x), int32_t(y)}; }
  Do step(double dx, double dy) {
    listen(); Do what = Do::done;
    if (movement) { const int32_t cx = int32_t(std::lround(dx)), cy = int32_t(std::lround(dy)); if (cx || cy) what = w.give(p, ::movement(cx, cy)); }
    else { x = std::clamp(x + dx, double(room.left), double(room.right - 1)); y = std::clamp(y + dy, double(room.top), double(room.bottom - 1)); what = w.give(p, moveTo(place().x, place().y)); }
    wait(w, p, 4000);
    return what;
  }
  Do press(uint8_t which, bool down) { listen(); return w.give(p, movement ? button(which, down) : button(which, down, place())); }
};
// A game with a pointer of its own: every frame it goes by what the mouse said meanwhile, times `speed`, and Windows' is put there.
struct OwnPointer {
  Windows& w; double speed; uint64_t frameUs; double x, y; long rawX, rawY; uint64_t next = 0;
  OwnPointer(Windows& windows, double factor, uint64_t frame) : w(windows), speed(factor), frameUs(frame), x(windows.at().x), y(windows.at().y), rawX(windows.rawX), rawY(windows.rawY) { w.game = [this] { play(); }; }
  void play() {
    if (w.now < next) return;
    next = w.now + frameUs;
    x = std::clamp(x + double(w.rawX - rawX) * speed, double(w.room.left), double(w.room.right - 1)); y = std::clamp(y + double(w.rawY - rawY) * speed, double(w.room.top), double(w.room.bottom - 1));
    rawX = w.rawX; rawY = w.rawY;
    if (!(w.at() == at())) w.put(at().x, at().y);
  }
  Spot at() const { return {int32_t(x), int32_t(y)}; }
};
// How many seconds a program had a pointer of its own, by the records.
double owned(const HeldPointer& p) { double out = 0; for (const Stay& stay : p.stays()) out += stay.of[Stay::own] / 10; return out; }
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

// A security prompt (the secure desktop) while a game hides its cursor: the client is told places for as long, so that it
// gives its own pointer back and the prompt can be pointed at; back on the desktop it is told how the game stands.
void prompt() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true);
  (void)p.event(moveTo(1000, 700)); wait(w, p, 5000);
  w.shown = false; wait(w, p, 60000);
  require(w.told.size() == 2 && w.told[1].movement, "the client was not told that the cursor is hidden");
  (void)p.event(button(1, true)); w.pass(1000);
  require(w.buttons == 1, "the button was not pressed in the game");
  p.pause(); w.pass(1000);
  require(w.buttons == 0, "a button stayed down under the prompt");
  require(w.told.size() == 3 && !w.told[2].movement && w.told[2].device == w.told[1].device && w.told[2].at == w.told[1].at && w.told[2].room == w.told[1].room,
          "the client was not told places when the secure desktop took the input");
  p.pause();
  require(w.told.size() == 3, "told twice");
  // Back on the desktop, the game as it was.
  wait(w, p, 60000);
  require(w.told.size() == 4 && w.told[3].movement, "the client was not told that the game still takes movement");
  // The cursor shows: a prompt changes nothing for the client. Nor where nothing is held.
  w.shown = true; wait(w, p, 60000);
  const size_t before = w.told.size();
  require(!w.told.back().movement, "the client was not told that the cursor shows");
  p.pause(); require(w.told.size() == before, "places were told to a client that sends places");
  p.hold(false, false); const size_t ended = w.told.size(); p.pause(); require(w.told.size() == ended, "told after the hold ended");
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
  // Nor where the mouse has not answered yet, or answers in that moment.
  for (const uint64_t after : {uint64_t(20000), uint64_t(45000)}) {
    Windows late; HeldPointer q(late.os()); late.stallUntil = late.now + 50000; q.hold(true, true); wait(late, q, after); late.shown = false; wait(late, q, 10000); late.shown = true; wait(late, q, 100000);
    require(q.device() && late.told.size() == (historyTells ? 2 : 1) && !late.told.back().movement && late.told.back().device, "a flicker of the cursor before the mouse had answered was told: " + std::to_string(late.told.size()));
  }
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
  if (!historyTells) return;
  // It is asked no more often for a program that moves the pointer all the time, and a question that is lost is no report that did not come.
  Windows w; w.deaf = true; HeldPointer p(w.os()); uint64_t next = 0; int n = 0; w.game = [&] { if (w.now >= next) { next = w.now + 10000; w.put(300 + ++n * 7 % 2000, 400); } }; p.hold(true, true); wait(w, p, 2900000);
  require(p.counts().reports <= 7 && !p.movement(), "it was asked " + std::to_string(p.counts().reports) + " times in three seconds while something else moved the pointer");
  Windows v; v.deaf = true; HeldPointer q(v.os()); q.hold(true, true); wait(v, q, 20000); v.put(600, 400); wait(v, q, 10000); v.deaf = false; wait(v, q, 40000); (void)q.event(moveTo(900, 500)); wait(v, q, 10000);
  require(q.device() && v.at() == Spot{900, 500} && !q.counts().silent, "a question that was lost counts as a report that did not come: " + std::to_string(q.counts().silent));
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

// A hand that rests trembles by a pixel. Where one count of the mouse is more than that the pointer stays as near as it can: nothing is missing
// then, also in the middle of a drag, however long that lasts.
void trembles() {
  for (const bool enhanced : {false, true}) for (const int speed : {10, 12, 13, 14, 17, 20}) for (const double scale : {1.0, 1.5, 2.0}) for (const bool toldScale : {true, false}) for (const bool drags : {false, true}) {
    if ((!enhanced && scale != 1.0) || (scale == 1.0 && !toldScale)) continue;
    Windows w; w.enhanced = enhanced; w.speed = speed; w.scale = scale; w.toldScale = toldScale; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); std::mt19937 random{unsigned(speed)};
    const std::string which = "speed " + std::to_string(speed) + ", scale " + std::to_string(scale) + (toldScale ? "" : " (not known)") + (enhanced ? ", precision on" : ", precision off") + (drags ? ", in a drag" : "");
    for (int i = 0; i < 200; ++i) (void)c.step(i % 50 < 25 ? 6.3 : -6.3, i % 2);
    for (int place = 0; place < 8; ++place) {
      for (int i = 0; i < 7; ++i) (void)c.step(int(random() % 9) - 4, int(random() % 9) - 4);
      if (drags) (void)c.press(1, true);
      for (int i = 0; i < 250; ++i) (void)c.step(i % 2 ? 1 : -1, place % 2 ? (i % 4 < 2 ? 1 : -1) : 0);
      if (drags) (void)c.press(1, false);
    }
    require(!c.turns && !p.counts().switches && !p.stays().empty() && p.stays()[0].of[Stay::stood] < 0.1 && !p.stays()[0].why, "a hand that rests and trembles was taken for a game, " + std::to_string(p.counts().switches) + " changes: " + which);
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
    // The mouse answers a little late, so that the first places are injected.
    Windows w; w.enhanced = enhanced; w.stallUntil = w.now + 20000; HeldPointer p(w.os()); p.hold(true, true); for (int i = 0; i < 12; ++i) { (void)w.give(p, moveTo(500 + i * 9, 400 + i * 5)); wait(w, p, 4000); }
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
    // A place right behind a click that the program still has: the pointer goes there, and never beyond it.
    for (int i = 0; i < 12; ++i) {
      const Spot from = w.at(); const int32_t way = from.x < 1280 ? 1 : -1; int32_t beyond = 0; const Spot click{from.x + way * 200, from.y}, behind{from.x + way * 450, from.y};
      w.game = [&] { beyond = std::max(beyond, (w.at().x - behind.x) * way); };
      (void)p.event(button(1, true, click)); (void)p.event(button(1, false, click)); wait(w, p, 35000); (void)p.event(moveTo(behind.x, behind.y)); wait(w, p, rest); w.game = {};
      require(w.at() == behind && beyond <= 3, "a place right behind a click: the pointer rests " + std::to_string(off(w.at(), behind)) + " px beside it and was " + std::to_string(beyond) + " px beyond it: " + which);
    }
    require(!p.movement() && !w.puts && !p.counts().silent && !p.counts().switches, "it was taken for a game (" + std::to_string(p.counts().switches) + " changes), or for a mouse that does not answer (" + std::to_string(w.puts) + " places injected, " + std::to_string(p.counts().silent) + " reports given up): " + which);
  }
  // It keeps the movements from the pointer. Half a second later movement goes on instead of places, one for one, and places come back after a
  // few strokes once it lets them through.
  for (const bool enhanced : {false, true}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    for (int i = 0; i < 100; ++i) (void)c.step(5, 2);
    const Spot still = w.at(); w.eats = true; const uint32_t reports = p.counts().reports; const uint64_t from = w.now;
    while (!c.movement && w.now - from < 2000000) require(c.step(-3, 0) == Do::done, "a place was not the mouse's");
    require(w.at() == still && c.movement && w.now - from <= 700000 && p.counts().reports - reports <= 12, std::to_string(p.counts().reports - reports) + " reports in " + std::to_string((w.now - from) / 1000) + " ms against a program that lets no movement through, " + (c.movement ? "then movement" : "and no movement after it"));
    const long raw = w.rawX; for (int i = 0; i < 500; ++i) require(c.step(2, 0) == Do::done, "movement was not the mouse's"); wait(w, p, 60000);
    require(w.rawX - raw == 1000 && c.movement && w.at() == still, "movement did not reach the program that lets none through: " + std::to_string(w.rawX - raw));
    w.eats = false; int strokes = 0; while (c.movement && strokes < 10) { for (int i = 0; i < 40; ++i) (void)c.step(strokes % 2 ? 6 : -6, 1); ++strokes; wait(w, p, 60000); c.listen(); }
    require(strokes == 3 && !w.injected, "places came back after " + std::to_string(strokes) + " strokes once movements came through again");
    c.x = 900; c.y = 300; require(c.press(1, true) == Do::done, "a click was not the mouse's"); w.pass(2000);
    require(w.buttons == 1 && w.presses.back().at == Spot{900, 300}, "a click beside its place once movements came through again");
  }
  // Places come back as soon where every report is late, where something puts the pointer elsewhere just before each stroke, and on a PC whose
  // pointer goes otherwise than Windows says: what was learned of it while it obeyed is still known, but not once the user has chosen another way.
  for (const uint64_t late : {uint64_t(450), uint64_t(60000), uint64_t(110000)}) for (const double scale : {1.0, 1.5}) for (const bool other : {false, true}) {
    Windows w; w.enhanced = scale > 1; w.scale = scale; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    for (int i = 0; i < 300; ++i) (void)c.step(i % 100 < 50 ? 7 : -7, i % 100 < 50 ? 2 : -2);
    if (other) { w.enhanced = false; wait(w, p, 100000); }
    w.eats = true; for (int i = 0; i < 400 && !c.movement; ++i) (void)c.step(-4, 0); require(c.movement, "a program that lets no movement through was not seen"); wait(w, p, 100000);
    w.eats = false; w.delayUs = late; int strokes = 0; while (c.movement && strokes < 20) { if (other) { w.put(w.at().x + 30, w.at().y - 25); wait(w, p, 10000); } for (int i = 0; i < 40; ++i) (void)c.step(strokes % 2 ? -6 : 6, strokes % 2 ? -1 : 1); ++strokes; wait(w, p, late + 100000); c.listen(); }
    require(strokes == 3, "places came back after " + std::to_string(strokes) + " strokes, reports " + std::to_string(late / 1000) + " ms late, scale " + std::to_string(scale) + (other ? ", the pointer put elsewhere" : ""));
  }
}

// A game that drops what a program injects of the mouse, without a word, and takes a USB mouse (as people report of games with an
// anti-cheat driver). The mouse is there, so everything goes through it, also where Windows' history gets nothing new or says nothing
// at all, and where reports are late: the pointer keeps up with the hand, and stands still only as long as the reports do.
void dropsInjected() {
  enum class History { tells, frozen, nothing };
  for (const bool enhanced : {false, true}) for (const History history : {History::tells, History::frozen, History::nothing}) for (const uint64_t stall : {uint64_t(0), uint64_t(40000), uint64_t(100000), uint64_t(250000)}) for (const bool again : {false, true}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    const std::string which = std::string(history == History::tells ? "history as ever" : history == History::frozen ? "history frozen" : "no history") + ", reports late by " + std::to_string(stall / 1000) + " ms now and then" + (enhanced ? ", precision on" : ", precision off") + (again ? ", locked in the game" : "");
    for (int i = 0; i < 100; ++i) (void)c.step(i < 50 ? 6 : -6, i < 50 ? 3 : -3);
    w.frozen = history == History::frozen; w.tells = history != History::nothing; w.drops = true;
    if (again) { p.hold(false, true); wait(w, p, 100000); p.hold(true, true); }
    wait(w, p, 30000);
    const uint32_t injected = w.injected; std::vector<double> behind; double t = 0; uint64_t standsSince = w.now, longest = 0; Spot last = w.at(); unsigned clicks = 0, beside = 0;
    for (int i = 0; i < 2500; ++i, t += 0.004) {
      if (stall && i % 500 == 250) w.stallUntil = w.now + stall;
      require(c.step(7 * 900 * std::cos(t * 7) * 0.004, 9.3 * 500 * std::cos(t * 9.3) * 0.004) == Do::done, "a place was not the mouse's: " + which);
      behind.push_back(off(w.at(), c.place()));
      if (!(w.at() == last)) { last = w.at(); standsSince = w.now; }
      longest = std::max(longest, w.now - standsSince);
      if (i % 100 == 50) { const size_t changes = w.changes.size(); require(c.press(1, true) == Do::done && c.press(1, false) == Do::done, "a click was not the mouse's: " + which); wait(w, p, stall + 4000); ++clicks; require(w.changes.size() == changes + 2, "a click was lost: " + which); beside += off(w.changes[changes].at, c.place()) > 1; }
    }
    wait(w, p, stall + 30000);
    require(w.injected == injected, std::to_string(w.injected - injected) + " inputs were injected although the mouse is there: " + which);
    require(!c.turns && !p.movement() && p.device() && !p.counts().silent, "it was taken for a game that wants movement, or the mouse given up: " + which);
    require(longest <= stall + 24000, "the pointer stood still for " + std::to_string(longest / 1000) + " ms: " + which);
    require(off(w.at(), c.place()) == 0 && quantile(behind, 0.5) <= 1 && quantile(behind, 0.9) <= 3 && !beside, "the pointer runs behind the hand by " + std::to_string(quantile(behind, 0.5)) + " / " + std::to_string(quantile(behind, 0.9)) + " px, " + std::to_string(beside) + " of " + std::to_string(clicks) + " clicks beside their place: " + which);
  }
  // Nothing comes from the mouse for longer than anyone waits. When it comes again it is used again, whatever the history says.
  for (const History history : {History::tells, History::frozen, History::nothing}) {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    for (int i = 0; i < 100; ++i) (void)c.step(6, 3);
    w.frozen = history == History::frozen; w.tells = history != History::nothing; w.drops = true; for (int i = 0; i < 50; ++i) (void)c.step(-6, 1);
    w.stallUntil = w.now + 3500000; for (int i = 0; i < 900; ++i) (void)c.step(i % 200 < 100 ? 3 : -3, 1);
    for (int i = 0; i < 300; ++i) (void)c.step(i % 100 < 50 ? 4 : -4, 0);
    const uint32_t injected = w.injected; const Spot from = w.at();
    for (int i = 0; i < 100; ++i) (void)c.step(5, 0);
    wait(w, p, 20000);
    require(w.injected == injected && !c.movement && w.at() == c.place() && w.at().x - from.x >= 400 && p.device(), "the mouse was not used again for its places after it had said nothing for 3.5 s, history " + std::to_string(int(history)));
  }
  // A button that went down before the mouse had answered goes up without it. A report is late just then, so that goes in at its place, the game
  // drops it, and Windows' history may have it all the same. The next click is the mouse's and at its place, and the pointer goes on with the hand.
  for (const bool written : {false, true}) for (const bool enhanced : {false, true}) for (unsigned seed = 1; seed <= 12; ++seed) {
    Windows w; w.enhanced = enhanced; w.drops = true; w.written = written; w.random.seed(seed); HeldPointer p(w.os()); w.stallUntil = w.now + 20000; p.hold(true, true); Client c(w, p);
    require(c.press(1, true) == Do::plain, "a button went to a mouse that had not answered"); for (int i = 0; i < 90; ++i) (void)c.step(6, 2);
    const std::string which = std::to_string(seed) + (written ? ", in the history" : "") + (enhanced ? ", precision on" : ", precision off");
    const uint64_t stall = written ? 100000 : 30000; w.stallUntil = w.now + stall; (void)c.step(17, 9); require(c.press(1, false) == Do::plain, "a button that the mouse did not press was let go by it"); const uint64_t from = w.now; uint64_t follows = 0;
    if (seed % 2) { wait(w, p, written ? 40000 : 2000); const size_t changes = w.changes.size(); require(c.press(1, true) == Do::done && c.press(1, false) == Do::done, "the next click was not the mouse's: " + which); wait(w, p, 30000); require(w.changes.size() == changes + 2 && off(w.changes[changes].at, c.place()) <= 1, "the click after a button that the game dropped is " + (w.changes.size() == changes + 2 ? std::to_string(off(w.changes[changes].at, c.place())) + " px beside its place: " : std::string("not there: ")) + which); }
    for (int i = 0; i < 400; ++i) { (void)c.step(5, i % 40 < 20 ? 2 : -2); if (off(w.at(), c.place()) > 3) follows = 0; else if (!follows) follows = w.now; }
    require(follows && follows - from <= stall + 50000 && !c.turns, "after a button that the game dropped the pointer follows " + (follows ? "after " + std::to_string((follows - from) / 1000) + " ms" : std::string("no more")) + ": " + which);
  }
  // Given up, and then a game hides the cursor: whatever comes late, all of its movement comes.
  {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    for (int i = 0; i < 100; ++i) (void)c.step(6, 3);
    w.stallUntil = w.now + 5000000; w.drops = true; for (int i = 0; i < 780; ++i) (void)c.step(i % 200 < 100 ? 3 : -3, 1);
    require(p.counts().silent == 1, "a mouse that said nothing for three seconds was not given up"); w.shown = false; wait(w, p, 60000); (void)c.step(0, 0);
    long before = w.rawX; for (const Windows::OnWire& on : w.wire) before += on.report.dx;
    for (int i = 0; i < 300; ++i) (void)c.step(4, 0);
    require(c.movement && w.wire.size() >= 300, "movement does not wait for the mouse"); for (int i = 0; i < 600 && !w.wire.empty(); ++i) wait(w, p, 20000);
    require(w.rawX - before == 1200 && w.injected < 800, std::to_string(w.rawX - before) + " of 1200 counts of movement came from a mouse that had been given up");
  }
  // The pointer cannot even be read. Movement goes on through the mouse as soon as Windows' history shows that it is not the mouse that is late,
  // and after seconds where that says nothing.
  for (const History history : {History::tells, History::frozen, History::nothing}) {
    Windows w; auto os = w.os(); bool stuck = false; Spot stands; os.at = [&] { w.question = 0; return std::optional<Spot>(stuck ? stands : w.at()); };
    HeldPointer p(std::move(os)); p.hold(true, true); Client c(w, p);
    for (int i = 0; i < 100; ++i) (void)c.step(6, 3);
    stuck = true; stands = w.at(); w.frozen = history == History::frozen; w.tells = history != History::nothing; w.drops = true;
    const uint64_t from = w.now; for (int i = 0; i < 900 && !c.movement; ++i) (void)c.step(3, 0);
    require(c.movement && p.device() && (history != History::tells || w.now - from <= 700000), "a pointer that cannot be read was waited for, " + std::to_string((w.now - from) / 1000) + " ms, history " + std::to_string(int(history)));
    const long raw = w.rawX; const uint32_t injected = w.injected; for (int i = 0; i < 500; ++i) (void)c.step(5, 0); wait(w, p, 20000);
    require(w.rawX - raw == 2500 && w.injected == injected && c.movement, "movement did not go through the mouse: " + std::to_string(w.rawX - raw) + ", history " + std::to_string(int(history)));
  }
}

// A game with a pointer of its own, which goes by what the mouse says at its own speed. Places cannot be kept there: after a few
// frames movement goes on, one for one, for as long as its window is in front, and from the first moment when it is again. One that
// goes as Windows does needs none of that.
void ownPointer() {
  for (const bool enhanced : {false, true}) for (const uint64_t frame : {uint64_t(16667), uint64_t(6944), uint64_t(4170)}) for (const double speed : {0.01, 0.05, 0.3, 0.6, 1.6, 2.5}) for (unsigned seed = 1; seed <= 3; ++seed) {
    Windows w; w.enhanced = enhanced; w.random.seed(seed); HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); std::mt19937 random{seed};
    const std::string which = "its speed " + std::to_string(speed) + ", a frame of " + std::to_string(frame) + " us, " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off");
    for (int i = 0; i < 100; ++i) (void)c.step(5, 2);
    require(!c.turns, "an ordinary desktop was taken for a game: " + which);
    w.front = 7; OwnPointer game(w, speed, frame); wait(w, p, 20000);
    // Strokes of a hand with rests between them.
    const auto strokes = [&](int times, const auto& each) { for (int i = 0; i < times; ++i) { const double a = (random() % 628) / 100.0, v = 4 + random() % 14; for (int n = 20 + int(random() % 40); n > 0; --n) { (void)c.step(v * std::cos(a), v * std::sin(a)); each(); } for (int n = int(random() % 30); n > 0; --n) { c.listen(); wait(w, p, 4000); } } };
    const uint64_t from = w.now; uint64_t places = 0; strokes(6, [&] { if (!c.movement) places = w.now - from; });
    require(c.movement && places <= (speed < 0.1 ? 1000000u : 450000u), "places went on for " + std::to_string(places / 1000) + " ms against a game's own pointer: " + which);
    const int turns = c.turns; strokes(60, [] {});
    require(c.turns <= turns + 2 && c.movement, "it went back and forth " + std::to_string(c.turns - turns) + " times: " + which);
    wait(w, p, 60000); const long rawX = w.rawX; const double at = game.x = 1200; game.y = 700; w.put(1200, 700); for (int i = 0; i < 20; ++i) (void)c.step(7, 0); wait(w, p, 60000);
    require(w.rawX - rawX == 140 && std::abs(game.x - at - 140 * speed) < 1 && !w.injected, "movement did not reach the game one for one: " + which);
    // Another window, and the game again; and the lock taken off and on in it.
    w.game = {}; w.front = 1; c.listen(); wait(w, p, 40000); c.listen();
    require(!c.movement, "movement went on in another window: " + which);
    (void)w.give(p, moveTo(400, 300)); wait(w, p, 10000); require(w.at() == Spot{400, 300}, "places do not work in another window: " + which);
    w.front = 7; w.game = [&game] { game.play(); }; wait(w, p, 60000); c.listen(); require(c.movement, "the game was not known again: " + which);
    p.hold(false, true); wait(w, p, 50000); const size_t told = w.told.size(); p.hold(true, true); require(w.told.size() == told + 1 && !w.told.back().movement, "a new lock did not begin afresh: " + which);
    c.listen(); strokes(6, [] {}); require(c.movement, "the game was not seen after the next lock: " + which);
  }
  // Seen as soon at the second lock in it, also where the game drops what is injected.
  for (const bool enhanced : {false, true}) for (const auto& [frame, speed] : std::vector<std::pair<uint64_t, double>>{{6944, 0.6}, {4170, 2.5}}) for (unsigned seed = 1; seed <= 40; ++seed) {
    Windows w; w.enhanced = enhanced; w.drops = true; w.random.seed(seed); HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); OwnPointer game(w, speed, frame); std::mt19937 random{seed};
    for (int lock = 0; lock < 2; ++lock) {
      const uint64_t from = w.now; uint64_t places = 0;
      for (int i = 0; i < 6; ++i) { const double a = (random() % 628) / 100.0, v = 4 + random() % 14; for (int n = 20 + int(random() % 40); n > 0; --n) { (void)c.step(v * std::cos(a), v * std::sin(a)); if (!c.movement) places = w.now - from; } for (int n = int(random() % 30); n > 0; --n) { c.listen(); wait(w, p, 4000); } }
      require(c.movement && places <= 600000, "places went on for " + std::to_string(places / 1000) + " ms against a game's own pointer at lock " + std::to_string(lock + 1) + ": its speed " + std::to_string(speed) + ", " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off"));
      p.hold(false, true); wait(w, p, 50000); p.hold(true, true); wait(w, p, 2000); c.listen();
    }
  }
  // While a button is down places go on there. The game takes the pointer at any moment, also in the middle of what the mouse brings: the next
  // place goes to the mouse all the same.
  for (const auto& [enhanced, takes, frame, speed] : std::vector<std::tuple<bool, uint64_t, uint64_t, double>>{{true, 0, 1000, 0.3}, {true, 0, 4170, 0.3}, {false, 2500, 4170, 0.9}, {false, 2500, 6944, 0.9}}) for (unsigned seed = 1; seed <= 6; ++seed) {
    Windows w; w.enhanced = enhanced; w.random.seed(seed); if (takes) w.watcher = [&takes] { return takes; }; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    (void)c.press(1, true); wait(w, p, 5000); OwnPointer game(w, speed, frame); uint32_t reports = w.reports; uint64_t since = w.now, longest = 0; double t = seed;
    for (int i = 0; i < 4000; ++i) { t += 0.004; (void)c.step(7 * 700 * std::cos(t * 7) * 0.004, 9.3 * 400 * std::cos(t * 9.3) * 0.004); longest = std::max(longest, w.now - since); if (w.reports != reports || c.movement) { reports = w.reports; since = w.now; } }
    require(longest <= 40000, "nothing went to the mouse for " + std::to_string(longest / 1000) + " ms against a game's own pointer, a button down: its speed " + std::to_string(speed) + ", a frame of " + std::to_string(frame) + " us, " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off"));
  }
  for (const uint64_t frame : {uint64_t(16667), uint64_t(6944)}) {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); OwnPointer game(w, 1, frame); std::mt19937 random{9}; std::vector<double> behind;
    for (int i = 0; i < 60; ++i) { const double a = (random() % 628) / 100.0, v = 4 + random() % 14; for (int n = 20 + int(random() % 40); n > 0; --n) { (void)c.step(v * std::cos(a), v * std::sin(a)); behind.push_back(off(w.at(), c.place())); } }
    require(!c.turns && quantile(behind, 0.9) <= 1, "a game whose pointer goes as Windows' does was given movement, or the pointer runs behind: " + std::to_string(quantile(behind, 0.9)));
  }
  // It takes the pointer at once, so that the mouse's movement and its own are found in one look.
  for (const double speed : {0.3, 1.7}) for (unsigned seed = 1; seed <= 4; ++seed) {
    Windows w; w.random.seed(seed); w.moment.seed(seed); w.delayUs = 100; w.jitterUs = 0; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); for (int i = 0; i < 100; ++i) (void)c.step(5, 2);
    require(!c.turns, "an ordinary desktop was taken for a game"); OwnPointer game(w, speed, 25); const uint64_t from = w.now; while (!c.movement && w.now - from < 3000000) (void)c.step(-6, 1);
    require(c.movement && w.now - from <= 200000, "places went on for " + std::to_string((w.now - from) / 1000) + " ms against a game that takes the pointer at once, its speed " + std::to_string(speed));
  }
  // Where it goes nearly as far as Windows', a stroke of it may look like Windows' own. The client is not told back and forth for that.
  for (const uint64_t frame : {uint64_t(16667), uint64_t(6944)}) for (const double speed : {0.9, 0.98, 1.04, 1.1, 1.25}) for (unsigned seed = 1; seed <= 2; ++seed) {
    Windows w; w.enhanced = true; w.random.seed(seed); HeldPointer p(w.os()); p.hold(true, true); Client c(w, p); OwnPointer game(w, speed, frame); std::mt19937 random{seed}; const uint64_t from = w.now;
    while (w.now - from < 60000000) {
      double a = (random() % 628) / 100.0; const double v = 4 + random() % 14; if (std::abs(w.at().x - 1280) > 700 || std::abs(w.at().y - 720) > 400) a = std::atan2(720.0 - w.at().y, 1280.0 - w.at().x);
      for (int n = 20 + int(random() % 40); n > 0; --n) (void)c.step(v * std::cos(a), v * std::sin(a));
      for (int n = int(random() % 30); n > 0; --n) { c.listen(); wait(w, p, 4000); }
    }
    require(c.movement && c.turns <= (speed > 0.95 && speed < 1.2 ? 5 : 1), "it went back and forth " + std::to_string(c.turns) + " times in a minute: a speed of " + std::to_string(speed) + ", a frame of " + std::to_string(frame) + " us, " + std::to_string(seed));
  }
  // One window, and a game in it for a while, again and again: places come back after a few strokes each time it lets the pointer be, some more
  // where that was a moment ago, and as few as at first once the client has let go of the mouse. A stroke that comes to an edge does not count.
  {
    Windows w; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
    const auto stroke = [&](int n, int32_t step = 6) { for (int i = 0; i < 40; ++i) (void)c.step(n % 2 ? step : -step, n % 2 ? 2 : -2); wait(w, p, 60000); c.listen(); };
    const auto played = [&] { { OwnPointer game(w, 0.3, 6944); for (int n = 0; n < 8; ++n) stroke(n); require(c.movement, "a game with its own pointer was not seen"); w.game = {}; } w.put(1280, 720); wait(w, p, 60000); int strokes = 0; while (c.movement && strokes < 100) stroke(strokes++); return strokes; };
    const int first = played(), second = played(), third = played(); p.hold(false, true); wait(w, p, 20000); p.hold(true, true); c.listen(); const int anew = played();
    require(first == 3 && second == 12 && third == 48 && anew == 3, "places came back after " + std::to_string(first) + ", " + std::to_string(second) + ", " + std::to_string(third) + ", " + std::to_string(anew) + " strokes");
    p.hold(false, true); wait(w, p, 20000); p.hold(true, true); c.listen(); { OwnPointer game(w, 0.3, 6944); for (int n = 0; n < 8; ++n) stroke(n); w.game = {}; }
    w.put(1280, 720); wait(w, p, 60000); stroke(0); stroke(1); w.put(100, 700); wait(w, p, 60000); stroke(0); require(c.movement && w.at().x == 0, "a stroke that an edge has cut counted"); w.put(1280, 720); wait(w, p, 60000); stroke(1); require(!c.movement, "a stroke that an edge has cut set the others back");
    // A hand that comes to the edge with every other stroke: those away from it count.
    { OwnPointer game(w, 0.3, 6944); for (int n = 0; n < 8; ++n) stroke(n); w.game = {}; } w.put(100, 700); wait(w, p, 60000); int strokes = 0; while (c.movement && strokes < 100) { stroke(strokes, strokes % 2 ? 6 : 8); ++strokes; }
    require(strokes == 24, "places came back after " + std::to_string(strokes) + " strokes, every other one to the edge");
  }
  // Somebody at the PC itself moves its mouse meanwhile. That looks alike, and is over as soon as a few strokes of the hand go as they should.
  Windows w; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
  for (int i = 0; i < 100; ++i) { (void)c.step(5, 2); if (i % 2) { w.keep({w.x + 6, w.y + 4}); w.x += 6; w.y += 4; } }
  require(c.movement, "another hand on the mouse was not seen"); wait(w, p, 60000);
  for (int n = 0; n < 3; ++n) { for (int i = 0; i < 40; ++i) (void)c.step(n % 2 ? 6 : -6, n % 2 ? 2 : -2); wait(w, p, 60000); c.listen(); }
  require(!c.movement && !w.injected, "movement went on after another hand had let go of the mouse"); (void)w.give(p, moveTo(400, 300)); wait(w, p, 10000); require(w.at() == Spot{400, 300}, "places do not work after another hand");
  // A program that puts the pointer elsewhere now and then, and nothing more, has none of its own.
  {
    Windows v; HeldPointer q(v.os()); q.hold(true, true); Client d(v, q); std::mt19937 random{4};
    for (int i = 0; i < 40; ++i) { for (int n = 0; n < 60; ++n) (void)d.step(i % 2 ? 6 : -6, n % 20 < 10 ? 3 : -3); v.put(int32_t(300 + random() % 1900), int32_t(200 + random() % 1000)); d.x = v.at().x; d.y = v.at().y; }
    require(!d.turns && !owned(q), "a program that puts the pointer elsewhere now and then was given movement");
  }
  // A game that shows its cursor and turns the view by it while a button is down, again and again: movement for that, places between.
  for (const bool enhanced : {false, true}) {
    Windows v; v.enhanced = enhanced; HeldPointer q(v.os()); q.hold(true, true); Client d(v, q); bool turning = false; Spot kept; uint64_t next = 0;
    v.game = [&] { if (turning && v.now >= next) { next = v.now + 6944; v.put(kept.x, kept.y); } };
    unsigned free = 0;
    for (int round = 0; round < 12; ++round) {
      for (int i = 0; i < 150; ++i) { (void)d.step(i % 50 < 25 ? 6 : -6, 2 - round % 2 * 4); if (i > 100) free += !d.movement; }
      kept = v.at(); (void)d.press(2, true); turning = true; for (int i = 0; i < 100; ++i) (void)d.step(5, 0);
      turning = false; (void)d.press(2, false);
    }
    // And one turn right after the other.
    for (int round = 0; round < 12; ++round) { for (int i = 0; i < 95; ++i) (void)d.step(i % 50 < 25 ? 6 : -6, 1); kept = v.at(); (void)d.press(2, true); turning = true; for (int i = 0; i < 100; ++i) (void)d.step(5, 0); turning = false; (void)d.press(2, false); }
    require(free >= 12 * 49 - 12 && !v.injected && !owned(q), "places did not come back between two turns of the view: " + std::to_string(free) + " of 588 steps, a pointer of its own for " + std::to_string(owned(q)) + " s");
  }
}

// The lock begins in a game that drops injected input, and the mouse gives its first answer late, or is plugged in only then. The pointer
// follows as soon as it has answered, and the client is told nothing else meanwhile. Where the game hides its cursor as the mouse comes,
// places begin as soon as it shows. The same where the pointer is at an edge, which cuts what the mouse says first.
void lockedIn() {
  enum class Begin { there, later, hidden };
  for (const Begin begin : {Begin::there, Begin::later, Begin::hidden}) for (const int history : {0, 1, 2}) for (const bool enhanced : {false, true}) for (const uint64_t late : {uint64_t(0), uint64_t(15000), uint64_t(40000), uint64_t(100000), uint64_t(200000), uint64_t(600000), uint64_t(1200000), uint64_t(2500000)}) for (unsigned seed = 1; seed <= 3; ++seed) {
    // 0: the history as ever, 1: nothing new comes into it, 2: it has the places that the game drops.
    if (history == 2 && (begin != Begin::there || late > 200000)) continue;
    Windows w; w.enhanced = enhanced; w.random.seed(seed); w.drops = true; w.frozen = history == 1; w.written = history == 2; w.now += seed * 7001; HeldPointer p(w.os()); Client c(w, p); double t = seed;
    const auto step = [&] { t += 0.004; (void)c.step(7 * 300 * std::cos(t * 7) * 0.004, 9.3 * 200 * std::cos(t * 9.3) * 0.004); };
    const std::string which = std::string(begin == Begin::there ? "the mouse is there" : begin == Begin::later ? "the mouse comes later" : "the mouse comes while the cursor is hidden") + ", its answer " + std::to_string(late / 1000) + " ms late, history " + std::to_string(history) + ", " + std::to_string(seed) + (enhanced ? ", precision on" : ", precision off");
    w.shown = begin != Begin::hidden; if (begin != Begin::there) { p.hold(true, false); for (int i = 0; i < 450; ++i) step(); }
    w.stallUntil = w.now + late; p.hold(true, true); if (begin == Begin::hidden) { for (const uint64_t until = w.now + late + 500000; w.now < until;) step(); w.shown = true; }
    const int before = c.turns; const uint64_t from = w.now; uint64_t follows = 0;
    for (int i = 0; i < 900; ++i) { step(); if (c.movement || off(w.at(), c.place()) > 3) follows = 0; else if (!follows) follows = w.now; }
    require(follows && follows - from <= (begin == Begin::hidden ? 24000 : late + 24000), "the pointer follows after " + (follows ? std::to_string((follows - from) / 1000) + " ms" : std::string("nothing")) + " in a game that drops injected input: " + which);
    require(c.turns - before == (begin == Begin::hidden) && !c.movement && !owned(p) && p.device(), "the client was told " + std::to_string(c.turns - before) + " changes, or it was taken for a game with its own pointer: " + which);
  }
  for (const Spot at : {Spot{0, 0}, Spot{2559, 0}, Spot{0, 1439}, Spot{2559, 1439}, Spot{0, 700}, Spot{1280, 0}, Spot{5, 3}}) for (const bool frozen : {false, true}) for (const bool enhanced : {false, true}) for (const int speed : {4, 10, 20}) {
    Windows w; w.enhanced = enhanced; w.speed = speed; w.drops = true; w.frozen = frozen; w.put(at.x, at.y); HeldPointer p(w.os()); Client c(w, p); wait(w, p, 1000); p.hold(true, true); wait(w, p, 4000);
    for (int i = 0; i < 50; ++i) (void)c.step(at.x > 1280 ? -4 : 4, at.y > 720 ? -3 : 3); wait(w, p, 20000);
    require(p.device() && !c.turns && off(w.at(), c.place()) <= finest(w), "a lock with the pointer at " + std::to_string(at.x) + "," + std::to_string(at.y) + " in a game that drops injected input: it is " + std::to_string(off(w.at(), c.place())) + " px away, speed " + std::to_string(speed) + (enhanced ? ", precision on" : ", precision off") + (frozen ? ", history frozen" : ""));
  }
}

// All of it at once, by chance: programs that have a pointer of their own, centre it, hide it or put it elsewhere, that watch the mouse or drop
// what is injected, a PC that is busy now and then, buttons, locks that end and begin again. As long as the hand moves something goes to the
// mouse, whatever moved the pointer at the same moment; and on the desktop afterwards the pointer is where the hand is, as if nothing had been.
void mixed() {
  // The first of them are those that have shown something wrong.
  std::vector<unsigned> seeds{113, 406, 464, 519, 650, 692, 954, 1281, 1412, 3915, 4179, 4825, 5400, 6511, 6538, 7003, 8407, 9230, 10212, 10695, 11860, 16024, 18212, 30332, 33986, 35716, 37864, 37904, 38456, 40130, 41829, 43106, 47142, 48166, 51422, 71163, 89698}; for (unsigned seed = 1; seed <= 300; ++seed) seeds.push_back(seed);
  for (const unsigned seed : seeds) {
    std::mt19937 random{seed * 7919}; const auto pick = [&random](unsigned n) { return unsigned(random() % n); };
    Windows w; w.random.seed(seed); w.moment.seed(seed + 1); w.now += seed * 911; w.enhanced = pick(2); w.speed = pick(3) ? 10 : int(3 + pick(16)); w.scale = pick(4) ? 1 : 1.25; w.toldScale = pick(2);
    w.drops = pick(2); w.written = w.drops && pick(4) == 0; if (pick(8) < 2) continue;
    const uint64_t takes = std::array<uint64_t, 6>{0, 0, 0, 300, 1200, 2500}[pick(6)]; if (takes) w.watcher = [takes] { return takes; };
    const unsigned busy = pick(3); const uint64_t stall = busy ? (busy == 1 ? 20000 : 120000) : 0;
    HeldPointer p(w.os()); Client c(w, p); const bool later = pick(2); std::optional<OwnPointer> own; uint64_t next = 0; bool held = false; std::string played;
    if (later) p.hold(true, false); else { if (stall && pick(2)) w.stallUntil = w.now + stall; p.hold(true, true); }
    uint64_t since = w.now, longest = 0; uint32_t reports = p.counts().reports; std::string where;
    const auto fresh = [&] { if (p.counts().reports == reports && !c.movement && !(w.at() == c.place())) return false; reports = p.counts().reports; since = w.now; return true; };
    for (unsigned phase = 0; phase < 12; ++phase) {
      if (phase == 1 && later) { if (stall) w.stallUntil = w.now + stall; p.hold(true, true); since = w.now; }
      const unsigned kind = pick(8); own.reset(); w.game = {}; w.shown = true; w.room = w.screen; const uint64_t frame = std::array<uint64_t, 4>{16667, 6944, 4170, 1000}[pick(4)]; if (pick(3) == 0) w.front = 1 + pick(3);
      played += " " + std::to_string(kind);
      if (kind == 1 || kind == 2) own.emplace(w, std::array<double, 6>{0.05, 0.3, 0.9, 1.0, 1.7, 2.5}[pick(6)], frame);
      else if (kind == 3) w.game = [&w, &next, frame] { if (w.now >= next) { next = w.now + frame; w.put(1280, 720); } };
      else if (kind == 4) w.shown = false;
      else if (kind == 5) w.game = [&w, &next, places = std::mt19937(seed + phase)]() mutable { if (w.now >= next) { next = w.now + 40000 + places() % 400000; const int32_t x = int32_t(places() % 2560); w.put(x, int32_t(places() % 1440)); } };
      if (pick(6) == 0) { p.hold(false, true); wait(w, p, 20000 + pick(100000)); if (stall && pick(2)) w.stallUntil = w.now + stall; p.hold(true, true); since = w.now; }
      for (unsigned stroke = 0; stroke < 6; ++stroke) {
        double a = pick(628) / 100.0; const double v = 3 + pick(14); if (std::abs(c.x - 1280) > 900 || std::abs(c.y - 720) > 500) a = std::atan2(720 - c.y, 1280 - c.x);
        if (pick(5) == 0) { (void)c.press(1, !held); held = !held; }
        if (stall && pick(3) == 0) w.stallUntil = w.now + stall;
        for (unsigned n = 20 + pick(40); n > 0; --n) {
          // The hand is slower than a pixel now and then: nothing needs to be sent for that.
          const Spot place = c.place(); const bool places = !c.movement; (void)c.step(v * std::cos(a), v * std::sin(a));
          if (!fresh() && ((places && c.place() == place) || (later && !phase))) since = w.now;
          if (const uint64_t from = std::max(since, w.stallUntil); w.now > from && w.now - from > longest) { longest = w.now - from; where = " in phase " + std::to_string(phase); }
        }
        for (unsigned n = pick(30); n > 0; --n) { c.listen(); wait(w, p, 4000); (void)fresh(); }
      }
    }
    require(longest <= 150000, "nothing went to the mouse for " + std::to_string(longest / 1000) + " ms although the hand moved, " + std::to_string(seed) + ":" + played + where);
    own.reset(); w.game = {}; w.shown = true; w.room = w.screen; w.front = 9; if (held) (void)c.press(1, false); wait(w, p, 400000); c.listen();
    for (int i = 0; i < 100; ++i) (void)c.step(i % 50 < 25 ? 5 : -5, 1); wait(w, p, 100000); c.listen(); for (int i = 0; i < 40; ++i) (void)c.step(3, i % 20 < 10 ? 2 : -2); wait(w, p, 60000);
    require(!c.movement && off(w.at(), c.place()) <= finest(w) + (w.toldScale || w.scale == 1 || !w.enhanced ? 1 : 3), "on the desktop after all that " + (c.movement ? std::string("movement goes on") : "the pointer is " + std::to_string(off(w.at(), c.place())) + " px beside the hand") + ", " + std::to_string(seed) + ":" + played);
  }
}

// In a game that takes movement a fine wheel's steps are added up to whole ones, for the mouse can say no others, and nothing is
// injected; turned the other way it begins anew.
void fineWheel() {
  Windows w; HeldPointer p(w.os()); p.hold(true, true); wait(w, p, 10000); w.shown = false; w.drops = true; wait(w, p, 50000); require(p.movement(), "the game was not seen");
  for (int i = 0; i < 16; ++i) { require(w.give(p, turn(30)) == Do::done, "a fine step was left to the caller in a game"); wait(w, p, 4000); }
  require(w.wheel == 4, "sixteen quarters of a step are " + std::to_string(w.wheel));
  for (const int delta : {90, -60, -60, 120, -240, 100, 100, 100}) (void)w.give(p, turn(delta)); wait(w, p, 10000);
  require(w.wheel == 4 - 1 + 1 - 2 + 2, "steps this way and that are " + std::to_string(w.wheel)); (void)w.give(p, turn(-50, {}, true)); (void)w.give(p, turn(-70, {}, true)); (void)w.give(p, turn(120 * 300)); wait(w, p, 10000);
  require(w.pan == -1 && w.wheel == 4 + 127 && !w.injected, "sideways, or more at once than a report says: " + std::to_string(w.pan) + ", " + std::to_string(w.wheel));
}

// What the records say: each window in front for itself, why movement was on there, and how the pointer went.
void records() {
  Windows w; w.speed = 14; HeldPointer p(w.os()); p.hold(true, true); Client c(w, p);
  const auto near = [](double value, double wanted, double part) { return std::abs(value - wanted) <= wanted * part + 0.5; };
  const auto of = [&p](uint64_t window) { for (const Stay& stay : p.stays()) if (stay.window == window) return stay; return Stay{}; };
  const auto text = [](const Stay& stay) { std::string out = std::to_string(stay.window) + (stay.full ? " full:" : ":"); for (const double value : stay.of) out += " " + std::to_string(value); return out; };
  const auto hand = [&](int steps) { double pixels = 0; Spot last = w.at(); for (int i = 0; i < steps; ++i) { (void)c.step(i % 100 < 50 ? 8 : -8, 0); pixels += std::hypot(w.at().x - last.x, w.at().y - last.y); last = w.at(); } return pixels; };
  require(p.stays().empty(), "a window that has just come has a record");
  double pixels = hand(1000); Stay one = of(1);
  require(one.window == 1 && !one.full && near(one.of[Stay::front], 40, 0.01) && one.speed == 14 && near(one.of[Stay::pixels], pixels, 0.01) && near(one.of[Stay::counts], pixels / 2, 0.03) && one.of[Stay::sent] >= 1000 && one.of[Stay::told] == one.of[Stay::sent], "an ordinary window: " + text(one) + ", " + std::to_string(pixels) + " px");
  for (const Stay::Of nothing : {Stay::hidden, Stay::bound, Stay::own, Stay::stood, Stay::injected, Stay::strays, Stay::ago}) require(one.of[nothing] < 0.2, "an ordinary window has reasons for movement: " + text(one));
  w.shown = false; wait(w, p, 2000000); w.shown = true; wait(w, p, 100000); w.clip({500, 400, 501, 401}); wait(w, p, 1000000); w.room = w.screen; wait(w, p, 100000); c.listen(); one = of(1);
  require(near(one.of[Stay::hidden], 20, 0.01) && near(one.of[Stay::bound], 10, 0.02) && !one.of[Stay::own], "a hidden cursor for 2 s and one on a spot for one: " + text(one));
  // A game that fills the screen, where the history stands still and the pointer is the game's own; and a window beside it, for a moment.
  w.front = 7; w.full = true; (void)hand(1000); Stay game = of(7);
  require(game.full && near(game.of[Stay::front], 40, 0.01) && !game.of[Stay::strays] && !game.of[Stay::own], "an ordinary game: " + text(game));
  w.frozen = true; (void)hand(500); Stay more = of(7); require(more.of[Stay::told] <= game.of[Stay::told] + 2 && more.of[Stay::sent] >= game.of[Stay::sent] + 500, "a history that stands still is not in it: " + text(more)); w.frozen = false;
  // Movements that Windows' history has got count where their places are not found there too, and so do the game's own.
  { const Stay still = of(7); OwnPointer own(w, 0.3, 6944); (void)hand(500); more = of(7); w.game = {}; const double sent = more.of[Stay::sent] - still.of[Stay::sent], told = more.of[Stay::told] - still.of[Stay::told];
    require(more.of[Stay::strays] >= 3 && more.of[Stay::own] >= 15 && more.of[Stay::own] <= 20.5 && more.of[Stay::stood] - still.of[Stay::stood] < 0.5, "a game's own pointer is not in it: " + text(more));
    require(told >= sent && told <= sent + 2000000 / 6944.0 + 1, "of " + std::to_string(sent) + " movements and the game's own the history has " + std::to_string(told)); }
  w.front = 8; w.full = false; wait(w, p, 1000000); w.front = 1; wait(w, p, 1500000);
  require(!of(8).window && near(of(7).of[Stay::ago], 25, 0.01) && of(1).of[Stay::ago] < 0.2, "a window that was there for a second has a record, or the time since the game is wrong: " + text(of(7)));
  // The game again: one record for one window. What goes in without the mouse is counted, and nothing once the client has let go.
  w.front = 7; w.full = true; w.enhanced = true; wait(w, p, 100000); require(of(7).speed == 14 + 32, "pointer precision is not in it: " + std::to_string(of(7).speed)); p.hold(true, false); const double before = of(7).of[Stay::injected]; (void)w.give(p, moveTo(5, 5)); (void)w.give(p, moveTo(9, 5)); more = of(7);
  require(more.of[Stay::injected] == before + 2 && more.of[Stay::front] > 80 && more.of[Stay::ago] < 0.2, "injected places are not in it: " + text(more));
  // The hand moves for two seconds and the pointer does not, for the game drops them; then the hand rests, and then it moves again and the pointer too.
  w.drops = true; c.listen(); c.x = 700; c.y = 500; const double stood = more.of[Stay::stood]; (void)hand(500); wait(w, p, 1000000); more = of(7); require(near(more.of[Stay::stood] - stood, 20, 0.05), "a pointer that stands still is not in it: " + text(more));
  w.drops = false; (void)hand(500); one = of(7); require(near(one.of[Stay::stood], more.of[Stay::stood], 0.01), "a pointer that goes with the hand stands still in it: " + text(one));
  p.hold(false, false); w.pass(3000000); (void)w.give(p, moveTo(50, 50)); more = of(7); require(near(more.of[Stay::front], one.of[Stay::front], 0.001) && more.of[Stay::injected] == one.of[Stay::injected], "it goes on after the hold: " + text(more));
  // What moved the pointer before the lock does not count.
  for (int i = 0; i < 40; ++i) w.put(600 + i, 500); p.hold(true, true); wait(w, p, 20000); require(of(7).of[Stay::told] <= more.of[Stay::told] + 2, "movements from before the lock are in it: " + text(of(7)));
  // Why places ended there: a pointer of the game's own, one that is put back again right after that has ended, and one that does not follow.
  p.hold(false, true); p.hold(true, true); w.enhanced = false; w.speed = 10; w.full = true; c.listen();
  require(of(7).why == Stay::taken, "a game's own pointer is known by something else in it: " + std::to_string(of(7).why)); w.front = 20; w.full = false; wait(w, p, 100000); c.listen(); w.eats = true; (void)hand(1000); w.eats = false; require(of(20).why == Stay::still, "a pointer that does not follow is known by something else in it: " + std::to_string(of(20).why));
  w.front = 21; wait(w, p, 100000); c.listen(); { uint64_t next = 0; int times = 0; w.game = [&] { if (w.now >= next && ++times % 120 < 60) { next = w.now + 4170; w.put(1280, 720); } else if (w.now >= next) next = w.now + 8000; }; (void)hand(1500); w.game = {}; }
  require(of(21).why & Stay::putBack, "a pointer that is put back again and again is known by something else in it: " + std::to_string(of(21).why));
  // A first-person game: hidden, and kept in its middle. That it stands still there is no news.
  w.front = 22; wait(w, p, 100000); c.listen(); w.shown = false; w.clip({900, 700, 901, 701}); (void)hand(2000); require(of(22).of[Stay::hidden] > 75 && of(22).of[Stay::stood] < 1 && !of(22).why, "a pointer that a game keeps stands still in it: " + text(of(22))); w.shown = true; w.room = w.screen; wait(w, p, 100000); c.listen(); w.front = 7;
  // The game first, then those that were longest in front, and no more than four of them, however many there were.
  p.hold(true, true); for (uint64_t i = 0; i < 60; ++i) { w.front = 100 + i; w.full = false; for (uint64_t n = 0; n < 32 + i; ++n) wait(w, p, 100000); }
  const auto all = p.stays(); require(all.size() == 4 && all[0].window == 7 && all[1].window == 159 && all[2].window == 158 && all[2].of[Stay::front] >= all[3].of[Stay::front], "the wrong windows have records: " + (all.empty() ? std::string("none") : text(all.front()) + " ... " + text(all.back())));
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

// What Windows says of the cursor, and whether an application hides it (CursorShown).
void cursorRule() {
  using R = CursorShown::Reads;
  const uint64_t back = CursorShown::backMs, step = 8;
  // The same reading every 8 ms, as the held pointer looks: whether every answer was the one wanted. `at` goes on.
  uint64_t at = 0;
  const auto reads = [&at, step](CursorShown& c, R what, uint64_t ms, bool wanted) { bool all = true; for (const uint64_t until = at + ms; at < until; at += step) all = c(what, at) == wanted && all; return all; };
  require(back % step == 0 && back >= 2000, "the test's steps do not fit the wait");
  {
    // An application's hiding is told with the reading that shows it, and so is its end.
    CursorShown c; at = 0;
    require(reads(c, R::picture, 100, true) && reads(c, R::none, back * 3, false) && reads(c, R::blank, 100, false) && reads(c, R::picture, 100, true) && !c.waits(), "an application's hiding was not told at once");
    require(!CursorShown()(R::none, 0), "a cursor that is none from the first reading was not taken for hidden");
  }
  {
    // A pen puts it away; Windows 11 has no picture for it then, nor with the first mouse input after it, until it gives it one again.
    CursorShown c; at = 0;
    require(reads(c, R::picture, 100, true) && reads(c, R::away, 800, true) && !c.waits(), "a cursor put away for a pen was taken for hidden");
    require(reads(c, R::none, back, true) && c.waits(), "the cursor that Windows had not given back yet was taken for hidden");
    require(reads(c, R::picture, 100, true) && !c.waits() && reads(c, R::none, 100, false) && !c.waits(), "a hiding after the picture was back was waited for");
    // The next pen has the whole wait again.
    require(reads(c, R::picture, 100, true) && reads(c, R::away, 100, true) && reads(c, R::none, back, true) && c.waits(), "an earlier wait shortened the next one");
  }
  {
    // An application that hid it while the pen was used is found when the wait is over, and stays found over the next pen.
    CursorShown c; at = 0;
    require(reads(c, R::picture, 100, true) && reads(c, R::away, 800, true) && reads(c, R::none, back, true) && !c(R::none, at) && !c.waits(), "a hiding that began under the pen was not told when the wait was over");
    at += step; require(reads(c, R::none, 1000, false) && reads(c, R::away, 1000, true) && reads(c, R::none, 100, false) && !c.waits(), "a cursor hidden before the pen was waited for after it");
  }
  {
    // Hidden before the pen: hidden after it at once. A picture without a pixel after it as well.
    CursorShown c; at = 0;
    require(reads(c, R::none, 100, false) && reads(c, R::away, 100, true) && reads(c, R::none, 100, false) && !c.waits(), "a game's hidden cursor was waited for after a pen");
    CursorShown blank; at = 0;
    require(reads(blank, R::picture, 100, true) && reads(blank, R::away, 100, true) && reads(blank, R::blank, 100, false) && reads(blank, R::none, 100, false), "a picture without a pixel after a pen was not taken for hidden");
  }
  {
    // The pen comes back before the picture does: the time without a picture goes on from where it was.
    CursorShown c; at = 0;
    require(reads(c, R::picture, 100, true) && reads(c, R::away, 100, true) && reads(c, R::none, back - 800, true) && reads(c, R::away, 96, true) && !c.waits(), "the pen that came back was taken for a hiding");
    require(reads(c, R::none, 808, true) && !c(R::none, at), "the wait began anew with the pen that came back");
  }
  {
    // Where Windows says nothing for a moment nothing changes. Readings far apart say nothing of each other: a pen of long ago is not
    // waited for, and neither is a hiding of long ago remembered. A pen from the first reading on: nothing was hidden.
    CursorShown c; at = 0;
    require(reads(c, R::picture, 100, true) && reads(c, R::away, 100, true) && reads(c, R::none, 400, true) && c(R::unknown, at) && c(R::unknown, at + step) && c.waits(), "a reading that says nothing changed the wait");
    at += step * 2; require(reads(c, R::none, back - 400 - step * 2, true) && !c(R::none, at), "a reading that says nothing made the wait longer or shorter");
    CursorShown old; at = 0;
    require(reads(old, R::picture, 100, true) && reads(old, R::away, 100, true), "a pen was taken for hidden"); at += CursorShown::apartMs + step;
    require(reads(old, R::none, 100, false), "a pen of long ago was waited for");
    at += CursorShown::apartMs + step; require(reads(old, R::away, 100, true) && reads(old, R::none, 100, true) && old.waits(), "a hiding of long ago was remembered");
    CursorShown first; at = 0;
    require(reads(first, R::away, 100, true) && reads(first, R::none, back, true) && first.waits() && !first(R::none, at), "a pen from the first reading on was not waited for");
  }
  {
    // With the pointer held: the mouse after a pen goes to its places, and nothing is told of movement, while Windows has no picture for
    // a second; an application that hides it after that is seen as ever, and one that hid it under the pen when the wait is over.
    Windows w; CursorShown rule; R now = R::picture;
    auto os = w.os(); os.shown = [&] { return rule(now, w.now / 1000); };
    HeldPointer p(std::move(os)); p.hold(true, false); wait(w, p, 50000);
    now = R::away; wait(w, p, 500000);
    now = R::none;
    for (int i = 0; i < 8; ++i) { require(p.event(moveTo(300 + i * 97, 200 + i * 61)) == Do::plain, "a place after a pen was made a movement"); w.inject(300 + i * 97, 200 + i * 61); wait(w, p, 120000); }
    require(!p.movement() && rule.waits() && std::none_of(w.told.begin(), w.told.end(), [](const Told& told) { return told.movement; }), "the mouse after a pen was taken for a game's");
    now = R::picture; wait(w, p, 100000); require(!p.movement() && !rule.waits(), "the picture did not end the wait");
    now = R::none; wait(w, p, 60000); require(p.movement() && w.told.back().movement, "a hiding after the picture was back was not seen");
    now = R::picture; wait(w, p, 100000); now = R::away; wait(w, p, 300000); require(!p.movement(), "a pen was taken for a game");
    now = R::none; wait(w, p, (back - 500) * 1000); require(!p.movement() && rule.waits(), "the wait ended early with the pointer held");
    wait(w, p, 600000); require(p.movement() && !rule.waits() && w.told.back().movement, "a hiding that began under the pen was never told with the pointer held");
  }
}

// Fingers beside the held mouse (edge-grab-v1): the stream's worker asks for lines with the same pointer, brings it back, and drags them with it.
// That is no application's pointer: the client is told nothing of it, and its mouse goes on to its places. With the USB mouse and without it.
void fingers() {
  for (const bool device : {true, false}) for (const bool enhanced : {false, true}) for (const bool browser : {false, true}) for (const int32_t pace : {1, 3, 14}) {
    Windows w; w.enhanced = enhanced; HeldPointer p(w.os()); p.hold(true, device); Client hand(w, p);
    const std::string which = std::string(device ? "" : "no USB mouse, ") + (enhanced ? "precision on" : "precision off") + (browser ? ", a browser" : ", a window") + ", pace " + std::to_string(pace);
    // The service says so at each question, and five times a second while the finger moves (ServiceSystemInput::finger).
    uint64_t said = 0; const auto say = [&](bool word) { if (word || w.now - said >= 200000) { said = w.now; p.finger(); } };
    // Over a browser all of it carries the time just before the finger came down (edge::earlier), and a place is told again by a pixel along the line and back.
    const auto go = [&](int32_t x, int32_t y, bool again = false) { if (browser && again) w.inject(x, y + 1); w.inject(x, y); };
    const auto rounds = [&](int count) { for (int i = 0; i < count; ++i) (void)hand.step(9 * std::cos(i * 0.1), 7 * std::sin(i * 0.13)); wait(w, p, 30000); require(off(w.at(), hand.place()) <= finest(w), "the mouse is " + std::to_string(off(w.at(), hand.place())) + " px from its place: " + which + ", " + std::to_string(count) + " steps, movement " + std::to_string(p.movement()) + "/" + std::to_string(hand.movement) + ", switches " + std::to_string(p.counts().switches) + ", told " + std::to_string(w.told.size()) + ", at " + std::to_string(w.now / 1000) + " ms"); };
    rounds(120);
    const size_t told = w.told.size();
    for (int round = 0; round < 8; ++round) {
      const Spot finger{900 + round * 40, 500 + round * 11}; w.stamp = browser ? uint32_t(w.now / 15625) - 1 : 0;
      // Two looks at the same lines, a moment apart; the finger rests in both.
      for (int looks = 0; looks < 2; ++looks) {
        const Spot was = w.at(); say(true);
        for (const int32_t beside : {0, -6, 0, -6, 9}) for (int n = 0; n < (browser ? 4 : 1); ++n) { go(finger.x + beside, finger.y, n > 0); wait(w, p, browser ? 20000 : 50000); }
        w.inject(was.x, was.y); wait(w, p, 40000);
        require(off(w.at(), was) <= 1, "the pointer did not stay where the look had brought it back: " + which);
      }
      // The line: there and back, and a finger that trembles at the end.
      say(true); go(finger.x - 6, finger.y); const uint64_t listens = w.now + 560000;  // from then on the time is now
      for (const int32_t way : {1, -1}) for (int i = 0; i < 40; ++i) { say(false); if (w.now >= listens) w.stamp = 0; go(w.at().x + way * pace, finger.y); wait(w, p, 8000); }
      for (int i = 0; i < 20; ++i) { say(false); if (w.now >= listens) w.stamp = 0; go(finger.x - 6 + (i & 1) * 3, finger.y); wait(w, p, 16000); }
      w.stamp = 0;
      const Spot end = w.at(); wait(w, p, 100000); require(off(w.at(), end) <= 1, "the pointer did not stay where the finger had left it: " + which);
      rounds(round % 2 ? 40 : 3);
    }
    require(w.told.size() == told && p.counts().switches == 0 && !p.movement(), "the finger's work was taken for an application's: " + which + ", " + std::to_string(w.told.size() - told) + " told, " + std::to_string(p.counts().switches) + " switches");
    // A game that begins right after that is seen as ever, once the finger has been gone for a while.
    const uint64_t gone = w.now; Spot spot{1280, 720}; w.game = [&] { if (w.now % 7000 < 25 && !(w.at() == spot)) w.put(spot.x, spot.y); };
    while (!hand.movement && w.now - gone < 4000000) (void)hand.step(4, 3);
    require(hand.movement && p.movement(), "a game that puts the pointer back was not seen after a finger: " + which);
  }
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
    bytes(); cursorRule(); fingers(); places(); curve(); clicks(); wheels(); hidden(); prompt(); putBack(); rooms(); without(); deaf(); starting(); order(); slow(); stalls(); busy(); overload(); asked(); unknownWay(); trembles(); standstill(); unread(); back(); dropped(); again(); watched(); dropsInjected(); ownPointer(); lockedIn(); mixed(); fineWheel(); records(); history(); taken(); ends(); blind();
    std::cout << "held pointer: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "held pointer test failed: " << error.what() << "\n";
    return 1;
  }
}
