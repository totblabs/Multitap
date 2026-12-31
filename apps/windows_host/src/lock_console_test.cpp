// lock-console-v1 with fakes for Windows: nothing is captured, injected or locked by these tests.
#include "agent.hpp"
#include "lock_console_entry.hpp"
#include "lock_console_service.hpp"
#include <deque>
#include <iostream>

namespace {
using namespace host;
using namespace host::lockconsole;
int checks = 0;
void require(bool value, const char* why) { ++checks; if (!value) throw std::runtime_error(why); }
using Bytes = std::vector<uint8_t>;
uint32_t u16(const Bytes& b, size_t at) { return uint32_t(b.at(at)) << 8 | b.at(at + 1); }
uint32_t u32(const Bytes& b, size_t at) { return u16(b, at) << 16 | u16(b, at + 2); }
void add(Bytes& b, std::initializer_list<int> more) { for (int v : more) b.push_back(uint8_t(v)); }
Picture picture(uint32_t w, uint32_t h, uint8_t blue, uint8_t green, uint8_t red) {
  Picture p; p.width = w; p.height = h; p.bgrx.resize(size_t(w) * h * 4);
  for (size_t i = 0; i < p.bgrx.size(); i += 4) { p.bgrx[i] = blue; p.bgrx[i + 1] = green; p.bgrx[i + 2] = red; p.bgrx[i + 3] = 9; }
  return p;
}
// What the broker says (server/src/console-rfb.mjs): its greeting up to the kind of security (one byte more follows), its order of colours, what noVNC 1.7.0 can read.
Bytes greeting() { Bytes b; for (char c : std::string("RFB 003.008\n")) b.push_back(uint8_t(c)); add(b, {1}); return b; }
Bytes redFirst() { return {0, 0, 0, 0, 32, 24, 0, 1, 0, 255, 0, 255, 0, 255, 0, 8, 16, 0, 0, 0}; }
Bytes encodings(std::initializer_list<int32_t> list) { Bytes b{2, 0, 0, uint8_t(list.size())}; for (int32_t v : list) { const uint32_t u = uint32_t(v); add(b, {int(u >> 24), int(u >> 16 & 255), int(u >> 8 & 255), int(u & 255)}); } return b; }
Bytes ask(bool incremental) { return {3, uint8_t(incremental ? 1 : 0), 0, 0, 0, 0, 16, 0, 16, 0}; }
Bytes scanKey(bool down, uint32_t keysym, uint8_t scan) { return {255, 0, 0, uint8_t(down ? 1 : 0), uint8_t(keysym >> 24), uint8_t(keysym >> 16), uint8_t(keysym >> 8), uint8_t(keysym), 0, 0, 0, scan}; }
Bytes charKey(bool down, uint32_t keysym) { return {4, uint8_t(down ? 1 : 0), 0, 0, uint8_t(keysym >> 24), uint8_t(keysym >> 16), uint8_t(keysym >> 8), uint8_t(keysym)}; }
Bytes pointerAt(uint8_t buttons, uint32_t x, uint32_t y) { return {5, buttons, uint8_t(x >> 8), uint8_t(x), uint8_t(y >> 8), uint8_t(y)}; }
bool give(RfbServer& rfb, const Bytes& b) { return rfb.receive(b.data(), b.size()); }
struct Rect { uint32_t x, y, w, h; int32_t encoding; Bytes data; };
std::vector<Rect> rects(const Bytes& b) {
  std::vector<Rect> all; if (b.empty()) return all;
  require(b.at(0) == 0, "an update begins with its type");
  size_t at = 4; const uint32_t count = u16(b, 2);
  for (uint32_t i = 0; i < count; ++i) {
    Rect r{u16(b, at), u16(b, at + 2), u16(b, at + 4), u16(b, at + 6), int32_t(u32(b, at + 8)), {}}; at += 12;
    const size_t size = r.encoding == 0 ? size_t(r.w) * r.h * 4 : r.encoding == -239 ? size_t(r.w) * r.h * 4 + size_t((r.w + 7) / 8) * r.h : r.encoding == -261 ? 1 : 0;
    require(at + size <= b.size(), "a rectangle is whole"); r.data.assign(b.begin() + ptrdiff_t(at), b.begin() + ptrdiff_t(at + size)); at += size; all.push_back(std::move(r));
  }
  require(at == b.size(), "an update says no more than its rectangles"); return all;
}

void greetingAndPictures() {
  std::vector<Pointer> pointers; std::vector<Key> keys;
  RfbServer rfb({[&](const Pointer& p) { pointers.push_back(p); }, [&](const Key& k) { keys.push_back(k); }});
  require(rfb.take().empty() && !rfb.wants(), "nothing is said before there is a picture");
  rfb.begin(130, 70);
  require(rfb.take() == Bytes({'R', 'F', 'B', ' ', '0', '0', '3', '.', '0', '0', '8', '\n'}), "the greeting");
  // A byte at a time, as a slow connection may bring it.
  auto hello = greeting(); hello.push_back(1);
  for (uint8_t b : hello) require(rfb.receive(&b, 1), "each byte is taken");
  const auto answers = rfb.take();
  require(answers.size() == 2 + 4 + 24 + 8 && answers[0] == 1 && answers[1] == 1 && u32(answers, 2) == 0 && u16(answers, 6) == 130 && u16(answers, 8) == 70, "one kind of security, accepted, and the screen's size");
  require(give(rfb, redFirst()) && give(rfb, encodings({7, 0, 1, -223, -239, -258, -261, 1464686180})) && !rfb.wants(), "what the page can read");
  require(give(rfb, ask(false)) && rfb.wants(), "a picture is asked for");
  auto now = picture(130, 70, 10, 20, 30);
  Shape arrow; arrow.width = 9; arrow.height = 2; arrow.hotX = 3; arrow.hotY = 1; arrow.bgrx.assign(72, 5); arrow.mask = {0x80, 0, 0xff, 0x80};
  bool refused = true;
  auto first = rects(rfb.update(now, &arrow, 2, refused));
  require(!refused && !rfb.wants(), "one request, one update");
  require(first.size() == 5 && first[0].encoding == -258 && first[0].w == 130 && first[0].h == 70 && first[1].encoding == -261 && first[1].data == Bytes{2}, "physical keys and the lock lights come first");
  require(first[2].encoding == -239 && first[2].x == 3 && first[2].y == 1 && first[2].w == 9 && Bytes(first[2].data.end() - 4, first[2].data.end()) == arrow.mask, "the pointer's shape with its hot spot and mask");
  require(first[3].encoding == 0 && first[3].w == 130 && first[3].h == 64 && first[4].y == 64 && first[4].h == 6, "the whole picture in rows");
  require(first[3].data[0] == 30 && first[3].data[1] == 20 && first[3].data[2] == 10 && first[3].data[3] == 0, "red first, as the page asked");
  require(give(rfb, ask(true)) && rfb.update(now, &arrow, 2, refused).empty() && rfb.wants(), "nothing changed: the request stays open");
  now.bgrx[(size_t(65) * 130 + 129) * 4] = 77;
  auto second = rects(rfb.update(now, &arrow, 2, refused));
  require(second.size() == 1 && second[0].x == 128 && second[0].y == 64 && second[0].w == 2 && second[0].h == 6 && second[0].data[(1 * 2 + 1) * 4 + 2] == 77, "only the tile that changed");
  // Caps Lock and another shape, without a change of the picture.
  arrow.hotX = 0;
  require(give(rfb, ask(true)), "asked"); auto third = rects(rfb.update(now, &arrow, 6, refused));
  require(third.size() == 2 && third[0].encoding == -261 && third[0].data == Bytes{6} && third[1].encoding == -239, "the lights and the shape alone");
  // Another size: told, then the whole picture.
  auto lesser = picture(64, 32, 1, 2, 3);
  require(give(rfb, ask(true)), "asked"); auto fourth = rects(rfb.update(lesser, &arrow, 6, refused));
  require(!refused && fourth.size() == 2 && fourth[0].encoding == -223 && fourth[0].w == 64 && fourth[0].h == 32 && fourth[1].w == 64 && fourth[1].h == 32, "a new size and its whole picture");
  // Input.
  require(give(rfb, scanKey(true, 'a', 0x1e)) && give(rfb, scanKey(false, 'a', 0x1e)) && give(rfb, charKey(true, 0xff0d)) && give(rfb, pointerAt(1, 500, 5)), "keys and the pointer");
  require(keys.size() == 3 && keys[0].down && keys[0].scan == 0x1e && !keys[1].down && keys[2].scan == 0 && keys[2].keysym == 0xff0d, "by place and by character");
  require(pointers.size() == 1 && pointers[0].x == 63 && pointers[0].y == 5 && pointers[0].buttons == 1, "a place beside the picture is its edge");
  // Copied text is passed over, also when it comes in parts, and what follows it is read.
  Bytes copied{6, 0, 0, 0, 0, 0, 0, 5, 'h', 'e'}; require(give(rfb, copied) && give(rfb, {'l', 'l', 'o', 5, 0, 0, 1, 0, 2}) && pointers.size() == 2 && pointers[1].x == 1, "copied text is not looked at");
}
void refusals() {
  const auto fresh = [] { auto rfb = std::make_unique<RfbServer>(RfbServer::Events{}); rfb->begin(100, 100); auto hello = greeting(); hello.push_back(0); require(give(*rfb, hello), "greeted"); return rfb; };
  { RfbServer rfb({}); const uint8_t b = 0; require(!rfb.receive(&b, 1), "bytes before the greeting"); }
  { RfbServer rfb({}); rfb.begin(1, 1); require(!give(rfb, {'R', 'F', 'B', ' ', '0', '0', '3', '.', '0', '0', '3', '\n'}), "another version"); }
  { RfbServer rfb({}); rfb.begin(1, 1); auto hello = greeting(); hello[12] = 2; require(!give(rfb, hello), "another kind of security"); }
  { auto rfb = fresh(); auto format = redFirst(); format[4] = 16; require(!give(*rfb, format) && !give(*rfb, ask(true)), "16-bit colour, and nothing after it"); }
  { auto rfb = fresh(); require(!give(*rfb, {9}), "an unknown message"); }
  { auto rfb = fresh(); require(!give(*rfb, scanKey(true, 'a', 0x1e)), "a key by its place before that was agreed"); }
  { auto rfb = fresh(); require(!give(*rfb, {6, 0, 0, 0, 0xff, 0xff, 0xff, 0xff}), "copied text without an end"); }
  { auto rfb = fresh(); require(!give(*rfb, {2, 0, 1, 0}), "more encodings than there are"); }
  { auto rfb = fresh(); bool refused = false; require(give(*rfb, encodings({0})) && give(*rfb, ask(false)), "raw only");
    auto all = rects(rfb->update(picture(100, 100, 1, 2, 3), nullptr, 7, refused)); require(!refused && all.size() == 2 && all[0].encoding == 0 && all[0].data[0] == 1, "blue first until something else is asked, and nothing that was not asked for");
    require(give(*rfb, ask(true)) && rfb->update(picture(50, 50, 1, 2, 3), nullptr, 7, refused).empty() && refused, "a new size that cannot be told"); }
}

// The helper's loop with a Windows of its own.
struct World {
  Config config{3, "S-1-5-21-1-2-3-1001"};
  Seen seen{3, Session::locked, "S-1-5-21-1-2-3-1001", true, true, true, true, 3};
  uint64_t now = 1000; int looks = 0;
  std::deque<Bytes> incoming; std::vector<Bytes> out; std::vector<Key> keys; std::vector<Pointer> pointers;
  bool hasPicture = true, isClosed = false, busy = false, lockApp = true; std::vector<unsigned> tries; int lifts = 0, captures = 0, released = 0, ticks = 0, most = 400;
  std::function<void(World&)> each;
  Picture screen = picture(100, 60, 1, 2, 3);
  Io io() {
    Io i;
    i.look = [this] { ++looks; return seen; };
    i.nowMs = [this] { return now; };
    i.lift = [this](unsigned before) { ++lifts; tries.push_back(before); return lockApp; };
    i.capture = [this](Picture& p) { ++captures; if (!hasPicture) return false; p = screen; return true; };
    i.shape = [] { return static_cast<const Shape*>(nullptr); };
    i.lights = [] { return uint8_t(0); };
    i.read = [this] { if (incoming.empty()) return Bytes(); auto b = std::move(incoming.front()); incoming.pop_front(); return b; };
    i.sent = [this] { return !busy; };
    i.send = [this](Bytes b) { out.push_back(std::move(b)); return true; };
    i.pointer = [this](const Pointer& p, uint32_t w, uint32_t h) { require(w == 100 && h == 60, "a place in the picture that was shown"); pointers.push_back(p); };
    i.key = [this](const Key& k) { keys.push_back(k); };
    i.release = [this] { ++released; };
    i.closed = [this] { return isClosed; };
    i.wait = [this](uint32_t ms) { now += ms; if (++ticks > most) isClosed = true; if (each) each(*this); };
    return i;
  }
  void greet() { auto b = greeting(); b.push_back(1); incoming.push_back(b); incoming.push_back(encodings({0, -223, -258})); incoming.push_back(ask(false)); }
};
void loop() {
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 40) x.incoming.push_back(scanKey(true, 0xff0d, 0x1c)); if (x.ticks == 42) x.seen.state = Session::unlocked; };
    require(run(w.config, w.io()) == End::unlocked && w.released == 1 && w.keys.size() == 1 && w.keys[0].scan == 0x1c, "the unlock ends it, and it lets go of what it holds");
    // The other side's greeting lay there from the start, so the greeting and its answers leave together.
    require(w.out.size() == 2 && w.out[0].size() == 12 + 2 + 4 + 24 + 8 && w.out[0][0] == 'R' && rects(w.out[1]).size() == 2, "greeting and answers, one picture: a still screen says nothing more"); }
  { World w; w.greet(); w.isClosed = true; require(run(w.config, w.io()) == End::closed && w.captures == 0, "the service closed the pipe"); }
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 20) { x.seen.state = Session::unknown; x.incoming.push_back(scanKey(true, 'a', 0x1e)); } if (x.ticks == 60) x.seen.state = Session::locked; if (x.ticks == 80) x.isClosed = true; };
    require(run(w.config, w.io()) == End::closed && w.keys.size() == 1, "between two states nothing is injected, and what came is not lost"); }
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 20) { x.seen.state = Session::unknown; x.incoming.push_back(ask(true)); } if (x.ticks == 22) require(x.incoming.empty(), "what comes meanwhile is read at once, or the wait ends at once each time"); if (x.ticks == 30) x.isClosed = true; };
    require(run(w.config, w.io()) == End::closed, "closed"); }
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 20) x.seen.state = Session::unknown; if (x.ticks >= 20) x.incoming.push_back(Bytes(300000, 1)); };
    require(run(w.config, w.io()) == End::protocol && w.ticks < 30, "and it is not kept without a limit"); }
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 20) x.seen.inputWinlogon = false; };
    const uint64_t from = w.now; require(run(w.config, w.io()) == End::picture && w.now - from >= waitScopeMs && w.now - from < waitScopeMs + 1000 && w.lifts == 0, "another desktop has the input for good: no picture, and nobody signed out"); }
  { World w; w.greet(); w.each = [](World& x) { if (x.ticks == 20) x.seen.state = Session::unknown; };
    require(run(w.config, w.io()) == End::scope, "nothing sure is said of the session for good"); }
  { // The lock app lies over the lock screen from the start and comes back later: a key each time, and what was typed meanwhile waits.
    World w; w.greet(); w.seen.inputWinlogon = false; w.seen.inputDefault = true; auto io = w.io();
    io.lift = [&w](unsigned before) { ++w.lifts; w.tries.push_back(before); if (w.lifts % 2 == 0) { w.seen.inputWinlogon = true; w.seen.inputDefault = false; } return true; };
    w.each = [](World& x) { if (x.ticks == 100) { x.seen.inputWinlogon = false; x.seen.inputDefault = true; x.incoming.push_back(scanKey(true, 'a', 0x1e)); } if (x.ticks == 300) x.seen.state = Session::unlocked; };
    require(run(w.config, io) == End::unlocked && w.lifts == 4 && w.tries == std::vector<unsigned>{0, 1, 0, 1} && w.keys.size() == 1 && w.captures > 0, "the lock app is taken away, twice"); }
  { // The unlock: the user's desktop has its input back, and Windows says "locked" a moment longer. No key goes there.
    World w; w.greet(); w.each = [](World& x) { if (x.ticks == 40) { x.seen.inputWinlogon = false; x.seen.inputDefault = true; } if (x.ticks == 40 + int(settledMs / tickMs)) x.seen.state = Session::unlocked; };
    require(run(w.config, w.io()) == End::unlocked && w.lifts == 0, "no key at the unlock"); }
  { // The desktops change places again and again: each time counts from its own beginning.
    World w; w.greet(); w.most = 120; w.each = [](World& x) { if (x.ticks >= 20) { const bool own = (x.ticks / 20) % 2 == 1; x.seen.inputWinlogon = !own; x.seen.inputDefault = own; } };
    require(run(w.config, w.io()) == End::closed && w.lifts == 0, "and none while it comes and goes"); }
  { World w; w.greet(); w.most = 5000; w.seen.inputWinlogon = false; w.seen.inputDefault = true; const uint64_t from = w.now;
    require(run(w.config, w.io()) == End::picture && w.captures == 0 && w.now - from >= coveredMs && w.now - from < coveredMs + 1000 && w.lifts > 10 && w.lifts < 20, "a lock app that does not go: said after a while"); }
  { World w; w.greet(); w.lockApp = false; w.seen.inputWinlogon = false; w.seen.inputDefault = true; const uint64_t from = w.now;
    require(run(w.config, w.io()) == End::picture && w.now - from < waitScopeMs + 1000, "something else is in front there: no key, no long wait"); }
  { const auto all = exitOf(exitBase + uint32_t(End::unlocked) + liftedBit + coveredBit); require(all.end == End::unlocked && all.lifted && all.covered, "how it ended, and that the lock app was there");
    require(!exitOf(ERROR_INVALID_PARAMETER).end && exitOf(ERROR_INVALID_PARAMETER).bare == ERROR_INVALID_PARAMETER && !exitOf(ERROR_TIMEOUT).end && !exitOf(0).end && exitOf(exitBase).end == End::closed, "Windows' own codes stay what they are");
    require(lockConsoleEnd(exitOf(exitBase + uint32_t(End::unlocked))) == 1 && lockConsoleEnd(exitOf(1)) == 1001 && lockConsoleEnd(exitOf(0xc0000005u)) == 0xc0000005u + 1000 && lockConsoleEnd(exitOf(0xffffffffu)) == 0xffffffffu, "and are recorded so that none reads as an end of this program"); }
  for (int which = 0; which < 5; ++which) { World w; w.greet(); w.each = [which](World& x) { if (x.ticks != 20) return; x.incoming.push_back(scanKey(true, 'a', 0x1e));
      if (which == 0) x.seen.state = Session::nobody; if (which == 1) x.seen.sid = "S-1-5-21-1-2-3-1002"; if (which == 2) x.seen.system = false; if (which == 3) x.seen.winSta0 = false; if (which == 4) x.seen.ownSession = 4; };
    require(run(w.config, w.io()) == End::scope && w.keys.empty() && w.ticks == 20, "signed out, another account, not SYSTEM, not WinSta0, another session: over at once, and the key that came with it is not pressed"); }
  { // The lock goes between two keys of one message: the second is not the lock screen's any more.
    World w; w.greet(); auto two = scanKey(true, 'a', 0x1e); const auto more = scanKey(false, 'a', 0x1e); two.insert(two.end(), more.begin(), more.end());
    w.each = [two](World& x) { if (x.ticks == 20) x.incoming.push_back(two); }; auto io = w.io(); io.key = [&w](const Key& k) { w.keys.push_back(k); w.seen.state = Session::unlocked; };
    require(run(w.config, io) == End::unlocked && w.keys.size() == 1, "each key asks again"); }
  { World w; w.hasPicture = false; w.greet(); const uint64_t from = w.now; require(run(w.config, w.io()) == End::picture && w.out.empty() && w.now - from >= firstPictureMs, "no picture of the lock screen: said, not waited for"); }
  { World w; w.greet(); w.incoming.push_back({77}); require(run(w.config, w.io()) == End::protocol && w.released == 1, "not RFB"); }
  { World w; w.greet(); w.busy = true; w.each = [](World& x) { if (x.ticks == 10) x.incoming.push_back(charKey(true, 'a')); if (x.ticks == 30) x.isClosed = true; };
    require(run(w.config, w.io()) == End::closed && w.out.empty() && w.captures == 1 && w.keys.size() == 1, "nothing is made while the last still leaves"); }
  { World w; w.config.sid.clear(); require(run(w.config, w.io()) == End::badConfig, "no account"); }
}
void commandLine() {
  const auto parse = [](std::vector<const wchar_t*> v) { return parseCommand(int(v.size()), v.data()); };
  const auto good = parse({L"x", L"--lock-console-v1", L"--session", L"2", L"--sid", L"S-1-5-21-9-8-7-1001", L"--in", L"1200", L"--out", L"1204"});
  require(good && good->session == 2 && good->sid == "S-1-5-21-9-8-7-1001" && good->in == 1200 && good->out == 1204, "the service's command line");
  require(!parse({L"x", L"--lock-console-v1", L"--session", L"0", L"--sid", L"S-1-5-21-9-8-7-1001", L"--in", L"1200", L"--out", L"1204"}), "no session");
  require(!parse({L"x", L"--lock-console-v1", L"--session", L"2", L"--sid", L"user", L"--in", L"1200", L"--out", L"1204"}), "no account");
  require(!parse({L"x", L"--lock-console-v1", L"--session", L"2", L"--sid", L"S-1-5-21-9-8-7-1001", L"--in", L"1200", L"--out", L"1200"}), "one handle twice");
  require(!parse({L"x", L"--lock-console-v1", L"--session", L"2", L"--sid", L"S-1-5-21-9-8-7-1001", L"--in", L"1200", L"--session", L"3"}), "a field twice");
  require(!parse({L"x", L"--lock-console-v1", L"--session", L"2"}), "too little");
}
void names() {
  require(named('A') && named('A')->text == U'A' && named(0x0100d55c)->text == 0xd55c && named(0xffb7)->text == U'7', "letters as themselves");
  require(named(0xff0d)->virtualKey == VK_RETURN && named(0xff08)->virtualKey == VK_BACK && named(0xffbe)->virtualKey == VK_F1 && named(0xffc9)->virtualKey == VK_F12 && named(0xffff)->extended, "the rest by their key");
  require(!named(0) && !named(0x0100d800) && !named(0x01000008) && !named(0xffeb), "no control characters, no half characters, no Windows key");
  using entry::pictureSize;
  const auto big = pictureSize(3840, 2160), same = pictureSize(1280, 800), tall = pictureSize(1080, 1920), wide = pictureSize(1920, 1080);
  require(big.cx == 1280 && big.cy == 720 && same.cx == 1280 && same.cy == 800 && tall.cx == 450 && tall.cy == 800 && wide.cx == 1280 && wide.cy == 720, "at most 1280 by 800, in the display's own shape");
}

// The service's side with a helper and a connection of the test's.
struct FakeHelper final : LockConsoleHelper {
  std::mutex m; std::condition_variable c; std::deque<Bytes> out; Bytes in; bool over = false, closedByUs = false; uint32_t code = exitBase;
  bool write(const uint8_t* d, size_t n) override { std::lock_guard l(m); if (over || closedByUs) return false; in.insert(in.end(), d, d + n); c.notify_all(); return true; }
  bool read(Bytes& b) override { std::unique_lock l(m); c.wait(l, [&] { return over || closedByUs || !out.empty(); }); if (out.empty()) return false; b = std::move(out.front()); out.pop_front(); return true; }
  void close() override { std::lock_guard l(m); closedByUs = true; c.notify_all(); }
  uint32_t ended() override { std::lock_guard l(m); return code; }
  void say(Bytes b) { std::lock_guard l(m); out.push_back(std::move(b)); c.notify_all(); }
  void exit(End end) { std::lock_guard l(m); over = true; code = exitBase + uint32_t(end); c.notify_all(); }
};
struct FakeChannel final : LockConsoleChannel {
  std::mutex m; std::condition_variable c; std::deque<Bytes> in; Bytes out; std::string reason; bool over = false, aborted = false, answers = true;
  bool send(const uint8_t* d, size_t n) override { std::lock_guard l(m); if (over) return false; out.insert(out.end(), d, d + n); c.notify_all(); return true; }
  bool receive(Bytes& b) override { std::unique_lock l(m); c.wait(l, [&] { return over || !in.empty(); }); if (in.empty()) return false; b = std::move(in.front()); in.pop_front(); return true; }
  void finish(const std::string& why) override { std::lock_guard l(m); reason = why; if (answers) over = true; c.notify_all(); }
  void abort() override { std::lock_guard l(m); over = aborted = true; c.notify_all(); }
  void say(Bytes b) { std::lock_guard l(m); in.push_back(std::move(b)); c.notify_all(); }
  void drop() { std::lock_guard l(m); over = true; c.notify_all(); }
};
template <class T, class F> bool eventually(T& on, F&& test) { std::unique_lock l(on.m); return on.c.wait_for(l, std::chrono::seconds(10), test); }
const std::string id = "0a1b2c3d-0000-4000-8000-00000000000a", id2 = "0a1b2c3d-0000-4000-8000-00000000000b";
Json open(const std::string& which) { return JsonParser::parse("{\"type\":\"host.lock-console.open\",\"consoleId\":\"" + which + "\"}"); }
struct Service {
  std::mutex m; std::condition_variable c; std::vector<std::string> sent, dialled; bool isLocked = true, canLaunch = true, canDial = true, asksForSas = false;
  std::vector<std::shared_ptr<FakeHelper>> helpers; std::vector<std::shared_ptr<FakeChannel>> channels;
  LockConsoleEnvironment environment() {
    LockConsoleEnvironment e;
    e.locked = [this]() -> std::optional<LockConsoleTarget> { std::lock_guard l(m); if (!isLocked) return {}; return LockConsoleTarget{2, "S-1-5-21-1-2-3-1001"}; };
    e.needsSas = [this] { std::lock_guard l(m); return asksForSas; };
    e.launch = [this](const LockConsoleTarget& t) -> std::shared_ptr<LockConsoleHelper> { std::lock_guard l(m); require(t.session == 2, "the console's session"); if (!canLaunch) return nullptr; helpers.push_back(std::make_shared<FakeHelper>()); c.notify_all(); return helpers.back(); };
    e.dial = [this](const std::string& which, const std::atomic<bool>&) -> std::shared_ptr<LockConsoleChannel> { std::lock_guard l(m); dialled.push_back(which); if (!canDial) { c.notify_all(); return nullptr; } channels.push_back(std::make_shared<FakeChannel>()); c.notify_all(); return channels.back(); };
    e.closing = std::chrono::milliseconds(200);
    return e;
  }
  LockConsole::Send send() { return [this](const std::string& text) { std::lock_guard l(m); sent.push_back(text); c.notify_all(); }; }
};
void service() {
  { Service s; { LockConsole console(s.environment(), s.send()); console.open(open(id));
      require(eventually(s, [&] { return s.channels.size() == 1; }) && s.dialled[0] == id, "a connection of its own for that Console");
      auto helper = s.helpers[0]; auto channel = s.channels[0];
      channel->say({1, 2, 3}); require(eventually(*helper, [&] { return helper->in == Bytes{1, 2, 3}; }), "the page's bytes reach the helper");
      helper->say({4, 5}); require(eventually(*channel, [&] { return channel->out == Bytes{4, 5}; }), "the picture reaches the page");
      helper->exit(End::unlocked); require(eventually(*channel, [&] { return !channel->reason.empty(); }) && channel->reason == "console_unlocked", "the page is told that Windows is unlocked"); }
    require(s.sent.empty(), "nothing is refused"); }
  { Service s; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return s.channels.size() == 1; }), "open");
    s.channels[0]->drop(); auto helper = s.helpers[0]; require(eventually(*helper, [&] { return helper->closedByUs; }), "the page went: the helper ends"); }
  { Service s; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return s.channels.size() == 1; }), "open");
    s.channels[0]->answers = false; s.helpers[0]->exit(End::scope); auto channel = s.channels[0]; require(eventually(*channel, [&] { return channel->aborted; }) && channel->reason == "console_identity_changed", "a page that does not answer the end is cut"); }
  { Service s; s.isLocked = false; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return !s.sent.empty(); }), "answered");
    require(s.sent[0] == "{\"type\":\"host.lock-console.refused\",\"consoleId\":\"" + id + "\",\"code\":\"not_locked\"}" && s.helpers.empty(), "not locked: no helper"); }
  { Service s; s.asksForSas = true; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return !s.sent.empty(); }), "answered");
    require(s.sent[0].find("\"needs_sas\"") != std::string::npos && s.helpers.empty() && s.dialled.empty(), "Ctrl+Alt+Del first: said at once, nothing is started"); }
  require(lockAsksForSas(0u, 1u, false) && !lockAsksForSas(1u, 0u, true), "the policy decides");
  require(lockAsksForSas({}, {}, true) && lockAsksForSas({}, 1u, true) && !lockAsksForSas({}, {}, false) && !lockAsksForSas({}, 1u, false) && lockAsksForSas({}, 0u, false), "without a policy a server asks, and Windows 10 and 11 only where an administrator chose it");
  { Service s; s.canLaunch = false; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return !s.sent.empty(); }) && s.sent[0].find("helper_failed") != std::string::npos && s.dialled.empty(), "no helper: no connection"); }
  { Service s; s.canDial = false; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return !s.sent.empty(); }) && s.sent[0].find("channel_failed") != std::string::npos && s.helpers[0]->closedByUs, "no connection: the helper ends"); }
  { Service s; LockConsole console(s.environment(), s.send()); console.open(open(id)); require(eventually(s, [&] { return s.channels.size() == 1; }), "open"); console.open(open(id2));
    require(eventually(s, [&] { return s.channels.size() == 2; }) && s.dialled[1] == id2 && s.channels[0]->aborted && s.helpers[0]->closedByUs, "a second one takes the first one's place"); console.stop(); require(s.channels[1]->aborted, "the service's end ends it");
    console.open(open(id)); Sleep(50); require(s.dialled.size() == 2, "nothing opens after that"); }
  { Service s; LockConsole console(s.environment(), s.send()); console.open(JsonParser::parse("{\"type\":\"host.lock-console.open\",\"consoleId\":\"../../x\"}")); Sleep(50); require(s.helpers.empty() && s.sent.empty(), "an id that is none"); }
}
// The helper's reader and writer over the real pipes of the launch (this process has both ends). Needs SYSTEM for the
// pipe's own DACL, so the pipe here is one of the test's.
void pipes() {
  const std::wstring name = L"\\\\.\\pipe\\MultitapLockConsoleTest." + std::to_wstring(GetCurrentProcessId());
  const auto pair = [&](bool toService, int n) {
    WinHandle kept(CreateNamedPipeW((name + std::to_wstring(n)).c_str(), (toService ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 65536, 65536, 0, nullptr));
    WinHandle other(CreateFileW((name + std::to_wstring(n)).c_str(), toService ? GENERIC_WRITE : GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    require(kept.value != INVALID_HANDLE_VALUE && other.value != INVALID_HANDLE_VALUE, "a pipe"); return std::pair{std::move(kept), std::move(other)};
  };
  auto in = pair(false, 1), out = pair(true, 2);
  WinHandle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId())), job(CreateJobObjectW(nullptr, nullptr));
  // The process is this one and never ends here: only the pipes are under test, and the job holds nothing.
  LockConsoleProcess service(std::move(job), std::move(process), std::move(in.first), std::move(out.first));
  entry::ByteReader reader(in.second.value);
  Bytes said(300000); for (size_t i = 0; i < said.size(); ++i) said[i] = uint8_t(i * 7);
  Bytes got; std::thread sender([&] { for (size_t at = 0; at < said.size(); at += 10000) require(service.write(said.data() + at, 10000), "written"); });
  for (int i = 0; i < 500 && got.size() < said.size(); ++i) { reader.wait(20); const auto b = reader.take(); got.insert(got.end(), b.begin(), b.end()); }
  sender.join(); require(got == said, "more than the reader holds at once arrives whole and in order");
  Bytes back; {
    entry::ByteWriter writer(out.second.value); Bytes big(3700000); for (size_t i = 0; i < big.size(); ++i) big[i] = uint8_t(i >> 8);
    require(writer.sent() && writer.send(big) && !writer.sent() && !writer.send({1}), "a picture larger than the pipe leaves in the background, one at a time");
    Bytes part; while (back.size() < big.size()) { require(service.read(part), "read"); back.insert(back.end(), part.begin(), part.end()); }
    for (int i = 0; i < 100 && !writer.sent(); ++i) Sleep(5);
    require(back == big && writer.sent() && !writer.broken() && writer.send({1, 2}), "whole, and then the next");
    require(service.read(part) && part == Bytes({1, 2}), "the next");
  }
  service.close(); for (int i = 0; i < 100 && !reader.closed(); ++i) reader.wait(20);
  require(reader.closed(), "the helper sees that the service closed");
  { WinHandle gone(std::move(out.second)); }
  Bytes none; require(!service.read(none), "the service sees that the helper is gone");
}
}  // namespace

int main() {
  const std::pair<const char*, void (*)()> all[] = {{"greeting and pictures", greetingAndPictures}, {"refusals", refusals}, {"loop", loop}, {"command line", commandLine}, {"names", names}, {"service", service}, {"pipes", pipes}};
  int passed = 0, failed = 0;
  for (const auto& [name, test] : all) try { test(); ++passed; } catch (const std::exception& error) { ++failed; std::cerr << name << ": " << error.what() << '\n'; }
  std::cout << "{\"kind\":\"lock-console-v1\",\"passed\":" << passed << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"osInputEmitted\":false,\"screenCaptured\":false}" << std::endl;
  return failed ? 1 : 0;
}
