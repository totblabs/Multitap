// pen-input-v1 on the host: frame validation, the mapping onto the streamed
// rectangle and the virtual screen's corner the pen device counts from, the
// injected POINTER_PEN_INFO frames of every phase, what Windows was found to
// need (a frame again every 50 ms, the eraser as INVERTED then ERASER, an "up"
// at the place of the frame before it), release on reset, failure and the hold
// limit, session gating on the actual worker Agent path, the hand-over to
// another injecting process and Session0 forwarding.
// The injection backend is substituted: no OS pen input is emitted.
#include "agent.hpp"
#include <iostream>
using namespace host;
namespace {
unsigned checks = 0;
void require(bool condition, const char* reason) { ++checks; if (!condition) throw std::runtime_error(reason); }
const std::string session = "00000000-0000-4000-8000-000000000082";
const RECT screen{0, 0, 1920, 1080};
std::string start(const std::string& extra) {
  return "{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":\"" + session + "\",\"resizeProtocol\":\"epoch-v1\",\"epoch\":0,\"monitor\":\"0\"" + extra + '}';
}
const std::string granted = ",\"penInputProtocol\":\"pen-input-v1\"";
std::string pen(const char* phase, double x = 0.5, double y = 0.5, const std::string& extra = "") {
  std::ostringstream out; out.precision(17);
  out << "{\"type\":\"input\",\"event\":\"pen\",\"phase\":\"" << phase << "\",\"x\":" << x << ",\"y\":" << y << extra << '}';
  return out.str();
}
std::optional<PenInput> parse(const std::string& json) { return penInputFrame(JsonParser::parse(json)); }
PenInput say(const char* phase, double x = 0.5, double y = 0.5, const std::string& extra = "") { return *parse(pen(phase, x, y, extra)); }

// Substituted synthetic pen device.
// Not a frame: the device was destroyed while its pen was down, which is how a stroke is given up (Fake's mark).
constexpr DWORD cancelFlags = 0xD0000000;
struct Fake {
  std::vector<POINTER_PEN_INFO> frames;
  std::vector<DWORD> results;  // per inject call; 0 when exhausted
  int opens = 0, drops = 0; bool openFails = false; POINT origin{};
  std::mutex mutex;
  PenInjectionBackend backend() {
    return {[this] { bool fails = false; { std::lock_guard lock(mutex); ++opens; fails = openFails; } if (fails) SetLastError(ERROR_NOT_SUPPORTED); return !fails; },
            [this](const POINTER_PEN_INFO& value) -> DWORD {
              std::lock_guard lock(mutex); frames.push_back(value);
              if (results.empty()) return 0;
              const DWORD result = results.front(); results.erase(results.begin()); return result;
            },
            [this] { std::lock_guard lock(mutex); return origin; },
            // The device is destroyed: no frame, so a mark is kept where a frame would be, at the place of the last one.
            [this] {
              std::lock_guard lock(mutex); ++drops;
              POINTER_PEN_INFO mark = frames.empty() ? POINTER_PEN_INFO{} : frames.back();
              mark.pointerInfo.pointerType = PT_PEN; mark.pointerInfo.pointerFlags = cancelFlags; frames.push_back(mark);
            }};
  }
  size_t count() { std::lock_guard lock(mutex); return frames.size(); }
  POINTER_PEN_INFO last() { std::lock_guard lock(mutex); return frames.back(); }
  POINTER_PEN_INFO at(size_t n) { std::lock_guard lock(mutex); return frames.at(n); }
};
constexpr DWORD hoverFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE;
constexpr DWORD downFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN;
constexpr DWORD moveFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE;
constexpr DWORD upFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_UP;
constexpr DWORD outFlags = POINTER_FLAG_UPDATE;
bool is(const POINTER_PEN_INFO& info, DWORD flags, LONG x, LONG y) {
  return info.pointerInfo.pointerType == PT_PEN && info.pointerInfo.pointerId == 0 && info.pointerInfo.pointerFlags == flags &&
         info.pointerInfo.ptPixelLocation.x == x && info.pointerInfo.ptPixelLocation.y == y && !info.pointerInfo.dwTime && !info.pointerInfo.PerformanceCount;
}
// The frames named are there in this order. Frames between them are allowed: the worker says a pen again every 50 ms
// by itself, and a busy test machine can let one in between two inputs.
struct Want { DWORD flags; LONG x, y; };
bool follows(const std::vector<POINTER_PEN_INFO>& frames, std::initializer_list<Want> wanted) {
  size_t next = 0;
  for (const auto& want : wanted) {
    while (next < frames.size() && !is(frames[next], want.flags, want.x, want.y)) ++next;
    if (next++ >= frames.size()) return false;
  }
  return true;
}
using Time = RemotePen::TimePoint;
using Place = RemotePen::Place;
const Time t0 = Time{} + std::chrono::hours(1);

void validation() {
  for (const char* phase : {"hover", "down", "move", "up", "out", "cancel"}) require(parse(pen(phase)).has_value(), "A phase was refused");
  require(parse(pen("down", 0, 1)).has_value() && parse(pen("down", 1, 0)).has_value(), "An edge was refused");
  require(parse(R"({"type":"input","event":"pen","phase":"down","x":0.5,"y":0.5,"sessionId":"s"})").has_value(), "A forwarded sessionId was refused");
  const auto parsed = parse(pen("move", 0.25, 0.75, ",\"pressure\":0.5,\"tiltX\":-30,\"tiltY\":12.5,\"barrel\":true,\"eraser\":false"));
  require(parsed && parsed->phase == PenPhase::move && parsed->x == 0.25 && parsed->y == 0.75 && parsed->pressure == 0.5 && parsed->tiltX == -30.0 && parsed->tiltY == 12.5 && parsed->barrel && !parsed->eraser,
          "Fields were not parsed exactly");
  const auto bare = parse(pen("hover"));
  require(bare && !bare->pressure && !bare->tiltX && !bare->tiltY && !bare->barrel && !bare->eraser, "A bare frame got attributes");
  require(parse(pen("down", 0.5, 0.5, ",\"pressure\":0")) && parse(pen("down", 0.5, 0.5, ",\"pressure\":1")) && parse(pen("down", 0.5, 0.5, ",\"tiltX\":-90,\"tiltY\":90")), "A limit value was refused");
  for (const auto& bad : {pen("press"), pen("down", -0.01), pen("down", 0.5, 1.01), pen("down", 0.5, 0.5, ",\"pressure\":1.5"), pen("down", 0.5, 0.5, ",\"pressure\":-0.1"),
                          pen("down", 0.5, 0.5, ",\"pressure\":\"1\""), pen("down", 0.5, 0.5, ",\"tiltX\":10"), pen("down", 0.5, 0.5, ",\"tiltY\":10"), pen("down", 0.5, 0.5, ",\"tiltX\":91,\"tiltY\":0"),
                          pen("down", 0.5, 0.5, ",\"tiltX\":0,\"tiltY\":-90.5"), pen("down", 0.5, 0.5, ",\"barrel\":1"), pen("down", 0.5, 0.5, ",\"eraser\":\"true\""), pen("down", 0.5, 0.5, ",\"rotation\":90"),
                          pen("down", 0.5, 0.5, ",\"sample\":1"), pen("down", 0.5, 0.5, ",\"id\":0"), std::string(R"({"type":"input","event":"pen","phase":"down","x":0.5})"),
                          std::string(R"({"type":"input","event":"pen","phase":"down","x":"0.5","y":0.5})"), std::string(R"({"type":"input","event":"pen","x":0.5,"y":0.5})"),
                          std::string(R"({"type":"input","event":"pen","phase":1,"x":0.5,"y":0.5})"), std::string(R"({"type":"input","event":"touch","phase":"down","x":0.5,"y":0.5})"),
                          std::string(R"({"type":"input.reset","event":"pen","phase":"down","x":0.5,"y":0.5})"), std::string("[]")})
    require(!parse(bad), "A malformed pen frame was accepted");
  require(penInputSessionRequested(JsonParser::parse(start(granted))), "A granted start was not recognized");
  require(!penInputSessionRequested(JsonParser::parse(start(""))), "An ungranted start enabled the pen");
  require(!penInputSessionRequested(JsonParser::parse(start(",\"penInputProtocol\":\"pen-input-v2\""))), "Another protocol value enabled the pen");
  require(!penInputSessionRequested(JsonParser::parse(start(",\"touchInputProtocol\":\"touch-input-v1\""))), "The touch grant enabled the pen");
  require(!penInputSessionRequested(JsonParser::parse(start(granted + ",\"mediaProtocol\":\"tracks-v1\""))), "Independent outputs enabled the pen");
  require(std::string(penInputProtocol) == "pen-input-v1", "Protocol marker changed");
}

void phases() {
  Fake fake; RemotePen pen(fake.backend(), [] { return screen; }, false);
  require(pen.place() == Place::away && !pen.held(), "A new pen is somewhere");
  require(pen.apply(say("hover", 0.25, 0.5), screen, t0) && fake.opens == 1 && fake.count() == 1 && is(fake.last(), hoverFlags, 480, 540) && pen.place() == Place::hovering, "The hover frame differs");
  require(pen.apply(say("hover", 0.5, 0.5), screen, t0) && fake.count() == 2 && is(fake.last(), hoverFlags, 960, 540), "The second hover frame differs");
  require(pen.apply(say("down", 0.5, 0.5, ",\"pressure\":0.5"), screen, t0) && fake.count() == 3 && is(fake.last(), downFlags, 960, 540) && pen.held(), "The down frame differs");
  require(pen.apply(say("move", 0.75, 0.25, ",\"pressure\":0.25"), screen, t0) && fake.count() == 4 && is(fake.last(), moveFlags, 1439, 270), "The move frame differs");
  // Up where it was: one frame, and the pen stays in range.
  require(pen.apply(say("up", 0.75, 0.25), screen, t0) && fake.count() == 5 && is(fake.last(), upFlags, 1439, 270) && pen.place() == Place::hovering, "The up frame differs");
  // Out of range from there.
  require(pen.apply(say("out", 0.75, 0.25), screen, t0) && fake.count() == 6 && is(fake.last(), outFlags, 1439, 270) && pen.place() == Place::away, "The out frame differs");
  // Down with nothing before it (Windows takes that), and up somewhere else: a movement there first.
  require(pen.apply(say("down", 0.1, 0.1), screen, t0) && fake.count() == 7 && is(fake.last(), downFlags, 192, 108), "A down from away differs");
  require(pen.apply(say("up", 0.5, 0.25), screen, t0) && fake.count() == 9 && is(fake.at(7), moveFlags, 960, 270) && is(fake.at(8), upFlags, 960, 270), "An up at a new place was not preceded by a movement there");
  // Out while down: lifted first, then gone.
  require(pen.apply(say("down", 0.5, 0.5), screen, t0) && pen.apply(say("out", 0.5, 0.5), screen, t0) && fake.count() == 12 && is(fake.at(10), upFlags, 960, 540) && is(fake.at(11), outFlags, 960, 540) &&
          pen.place() == Place::away, "An out while down did not lift the pen first");
  // A cancel ends where the pen was and takes it away.
  require(pen.apply(say("down", 0.5, 0.5), screen, t0) && pen.apply(say("cancel", 0.9, 0.9), screen, t0) && fake.count() == 14 && is(fake.last(), cancelFlags, 960, 540) && pen.place() == Place::away,
          "A cancel did not end at the previous place");
  require(pen.apply(say("hover", 0.5, 0.5), screen, t0) && pen.apply(say("cancel", 0.9, 0.9), screen, t0) && fake.count() == 16 && is(fake.last(), outFlags, 960, 540) && pen.place() == Place::away,
          "A cancel in range did not take the pen away");
  // The stroke given up took its device with it, and the next frame made a new one; a pen in range goes with a frame.
  require(fake.opens == 2 && fake.drops == 1 && pen.stats().givenUp == 1 && pen.stats().strokes == 4, "The device was not made anew after a stroke was given up, or the strokes were miscounted");
}

void origin() {
  // The device counts from the virtual screen's top left corner. An output left of and above the primary one puts
  // that corner at a negative place: screen pixel (-1280,-100) is the device's (0,0).
  Fake fake; fake.origin = POINT{-1280, -100};
  const RECT desktop{-1280, -100, 1920, 1080}, left{-1280, -100, 0, 620};
  RemotePen pen(fake.backend(), [desktop] { return desktop; }, false);
  require(pen.apply(say("down", 0, 0), left, t0) && is(fake.last(), downFlags, 0, 0), "The corner of an output at the virtual screen's corner is not the device's 0,0");
  require(pen.apply(say("move", 1, 1), left, t0) && is(fake.last(), moveFlags, 1279, 719), "The far corner of that output differs");
  require(pen.apply(say("up", 1, 1), left, t0) && pen.apply(say("down", 0, 0), screen, t0) && is(fake.last(), downFlags, 1280, 100), "The primary output's corner was not counted from the virtual screen's corner");
  // Areas the desktop does not contain, and no area at all, are refused; so is an empty backend.
  Fake other; RemotePen outside(other.backend(), [] { return screen; }, false);
  require(!outside.apply(say("down"), RECT{1920, 0, 3840, 1080}, t0) && !outside.apply(say("down"), RECT{}, t0) && other.count() == 0 && other.opens == 0, "A frame outside the desktop was accepted");
  RemotePen empty(PenInjectionBackend{}, [] { return screen; }, false);
  require(!empty.apply(say("down"), screen, t0), "An empty backend accepted a frame");
}

void sequencing() {
  Fake fake; RemotePen pen(fake.backend(), [] { return screen; }, false);
  // A reset the client has not seen yet: what it still says of a pen that is gone is passed over.
  require(pen.apply(say("move"), screen, t0) && pen.apply(say("up"), screen, t0) && pen.apply(say("out"), screen, t0) && pen.apply(say("cancel"), screen, t0) && fake.count() == 0 && fake.opens == 0,
          "A pen that is away was moved, lifted or taken away");
  require(pen.apply(say("down"), screen, t0), "A down was refused");
  // A down while down: the lift before it was lost on its way. That stroke is given up (its device goes, so Windows
  // ends it without a click at the old place), and the frame is a new stroke on a new device.
  require(pen.apply(say("down", 0.2, 0.2), screen, t0) && fake.drops == 1 && fake.opens == 2 && pen.held() && is(fake.last(), downFlags, 384, 216) &&
          pen.stats().lostLifts == 1 && pen.stats().givenUp == 1, "A down while down did not give the old stroke up and begin a new one");
  // A hover while down likewise: the pen is in range and no longer down.
  require(pen.apply(say("hover", 0.3, 0.3), screen, t0) && fake.drops == 2 && fake.opens == 3 && pen.place() == Place::hovering && is(fake.last(), hoverFlags, 576, 324) &&
          pen.stats().lostLifts == 2 && pen.stats().givenUp == 2, "A hover while down did not give the stroke up");
  // In range without being down: a movement or an up is passed over, a hover goes on.
  const auto lifted = fake.count();
  require(pen.apply(say("move"), screen, t0) && pen.apply(say("up"), screen, t0) && fake.count() == lifted, "A stroke's frame without a stroke was injected");
  require(pen.apply(say("hover", 0.1, 0.1), screen, t0) && fake.count() == lifted + 1, "A hover in range was not injected");
}

void attributes() {
  Fake fake; RemotePen pen(fake.backend(), [] { return screen; }, false);
  // In range the pen has no pressure whatever the client says; tilt and the barrel button are told.
  require(pen.apply(say("hover", 0.5, 0.5, ",\"pressure\":0.4,\"tiltX\":-30,\"tiltY\":12.4,\"barrel\":true"), screen, t0), "A hover was refused");
  auto info = fake.last();
  require(info.penMask == (PEN_MASK_TILT_X | PEN_MASK_TILT_Y) && info.tiltX == -30 && info.tiltY == 12 && info.penFlags == PEN_FLAG_BARREL && info.pressure == 0, "The hover's attributes differ");
  require(pen.apply(say("down", 0.5, 0.5, ",\"pressure\":0.5"), screen, t0), "A down was refused");
  info = fake.last();
  require(info.penMask == (PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y) && info.pressure == 512 && info.tiltX == -30 && info.penFlags == PEN_FLAG_NONE, "Pressure was not scaled to 0..1024, or the tilt was not kept, or the button stayed");
  // A pen that is down presses at least a little, and never more than all.
  require(pen.apply(say("move", 0.5, 0.5, ",\"pressure\":0"), screen, t0) && fake.last().pressure == 1, "A stroke with no pressure was injected as none");
  require(pen.apply(say("move", 0.5, 0.5, ",\"pressure\":1"), screen, t0) && fake.last().pressure == 1024, "Full pressure differs");
  // A frame that names no pressure keeps the last one.
  require(pen.apply(say("move", 0.6, 0.5), screen, t0) && fake.last().pressure == 1024 && (fake.last().penMask & PEN_MASK_PRESSURE), "The pressure was not kept");
  require(pen.apply(say("up", 0.6, 0.5), screen, t0) && !(fake.last().penMask & PEN_MASK_PRESSURE) && fake.last().pressure == 0, "A lifted pen still presses");
  // The eraser: INVERTED in range, ERASER as well while it is down.
  require(pen.apply(say("hover", 0.5, 0.5, ",\"eraser\":true"), screen, t0) && fake.last().penFlags == PEN_FLAG_INVERTED, "The eraser in range is not INVERTED");
  require(pen.apply(say("down", 0.5, 0.5, ",\"eraser\":true,\"pressure\":0.3"), screen, t0) && fake.last().penFlags == (PEN_FLAG_INVERTED | PEN_FLAG_ERASER), "The eraser while down is not INVERTED and ERASER");
  require(pen.apply(say("up", 0.5, 0.5, ",\"eraser\":true"), screen, t0) && fake.last().penFlags == PEN_FLAG_INVERTED, "The lifted eraser differs");
  // A pen that left and comes back says its lean and its pressure anew: what the last one said is gone.
  require(pen.apply(say("out", 0.5, 0.5), screen, t0) && pen.place() == Place::away, "The pen did not leave");
  require(pen.apply(say("hover", 0.5, 0.5), screen, t0) && fake.last().penMask == PEN_MASK_NONE && fake.last().tiltX == 0 && fake.last().tiltY == 0, "A pen that came back kept the last one's tilt");
  require(pen.apply(say("down", 0.5, 0.5), screen, t0) && fake.last().penMask == PEN_MASK_NONE && fake.last().pressure == 0, "A pen that came back kept the last one's pressure");
  require(pen.apply(say("up", 0.5, 0.5), screen, t0), "An up was refused");
  // A pen without pressure or tilt gets no mask at all.
  Fake plain; RemotePen bare(plain.backend(), [] { return screen; }, false);
  require(bare.apply(say("down"), screen, t0) && plain.last().penMask == PEN_MASK_NONE && plain.last().penFlags == PEN_FLAG_NONE, "A pen without attributes got a mask");
}

void keepAlive() {
  Fake fake; RemotePen pen(fake.backend(), [] { return screen; }, false);
  pen.tick(t0);
  require(fake.count() == 0, "A keep-alive without a pen injected");
  require(pen.apply(say("down", 0.5, 0.5, ",\"pressure\":0.5"), screen, t0), "A down was refused");
  pen.tick(t0 + std::chrono::milliseconds(49));
  require(fake.count() == 1, "A keep-alive came before its period");
  pen.tick(t0 + std::chrono::milliseconds(50));
  require(fake.count() == 2 && is(fake.last(), moveFlags, 960, 540) && fake.last().pressure == 512, "A pen held still was not said again as it was");
  // In range it is said again too, without being down.
  require(pen.apply(say("up", 0.5, 0.5), screen, t0 + std::chrono::milliseconds(60)), "An up was refused");
  pen.tick(t0 + std::chrono::milliseconds(120));
  require(fake.count() == 4 && is(fake.last(), hoverFlags, 960, 540), "A pen in range was not said again");
  // A client frame resets the hold limit; without one the pen is taken away.
  require(pen.apply(say("down", 0.5, 0.5), screen, t0 + std::chrono::seconds(20)), "A down was refused");
  pen.tick(t0 + std::chrono::seconds(49));
  require(pen.held(), "The pen ended before the hold limit");
  pen.tick(t0 + std::chrono::seconds(50));
  require(pen.place() == Place::away && is(fake.last(), cancelFlags, 960, 540), "The hold limit did not abandon the stroke");
  const auto gone = fake.count();
  pen.tick(t0 + std::chrono::seconds(51));
  require(fake.count() == gone && pen.stats().keepAlives >= 3, "A pen that is away was said again, or keep-alives were not counted");
  // The automatic thread says a held pen again on its own and stops with it.
  Fake automatic;
  {
    RemotePen timed(automatic.backend(), [] { return screen; }, true);
    require(timed.apply(say("down"), screen, std::chrono::steady_clock::now()), "A timed down was refused");
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    require(automatic.count() >= 3, "The keep-alive thread did not say a held pen again");
    timed.release();
    const auto released = automatic.count();
    require(automatic.last().pointerInfo.pointerFlags == cancelFlags, "release() did not abandon the stroke");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    require(automatic.count() == released, "Keep-alives went on after release");
    require(timed.apply(say("down"), screen, std::chrono::steady_clock::now()), "A down after release was refused");
  }
  require(automatic.last().pointerInfo.pointerFlags == cancelFlags, "Destruction did not abandon a stroke");
}

void failures() {
  // ERROR_NOT_READY is tried again; the frame then goes in.
  Fake busy; busy.results = {ERROR_NOT_READY};
  RemotePen retried(busy.backend(), [] { return screen; }, false);
  require(retried.apply(say("down"), screen, t0) && busy.count() == 2 && retried.held(), "NOT_READY was not tried again");
  // Any other failure forgets the pen; the next frame starts afresh.
  Fake denied; RemotePen pen(denied.backend(), [] { return screen; }, false);
  require(pen.apply(say("down"), screen, t0), "A down was refused");
  denied.results = {ERROR_ACCESS_DENIED};
  require(!pen.apply(say("move", 0.6, 0.6), screen, t0), "A refused injection was reported as applied");
  require(pen.place() == Place::away && pen.stats().lastError == ERROR_ACCESS_DENIED && pen.stats().failures == 1, "A failure did not forget the pen");
  // Windows would lift a pen it hears no more of by itself, as a tap: the stroke is given up.
  require(denied.drops == 1 && denied.last().pointerInfo.pointerFlags == cancelFlags, "A stroke Windows refused to go on with was not given up");
  const auto after = denied.count();
  require(pen.apply(say("move", 0.6, 0.6), screen, t0) && denied.count() == after, "A stroke Windows had ended was moved on");
  require(pen.apply(say("down"), screen, t0) && pen.held() && is(denied.last(), downFlags, 960, 540), "A new stroke after a failure was refused");
  // A failed keep-alive (a desktop switch or a display change) does the same.
  denied.results = {ERROR_INVALID_PARAMETER};
  pen.tick(t0 + std::chrono::seconds(1));
  require(pen.place() == Place::away && denied.drops == 2, "A failed keep-alive kept its pen");
  // A frame refused while the pen is only in range gives no stroke up, but its device goes: one that Windows no
  // longer takes frames for would refuse every later frame too. It is not made anew at once (where the refusal
  // stays, every frame would make one), and after the rest the pen is there again.
  Fake over; RemotePen hovering(over.backend(), [] { return screen; }, false);
  require(hovering.apply(say("hover"), screen, t0), "A hover was refused");
  over.results = {ERROR_ACCESS_DENIED};
  require(!hovering.apply(say("down"), screen, t0) && hovering.place() == Place::away && over.drops == 1 && hovering.stats().givenUp == 0 && hovering.stats().devicesDropped == 1,
          "A refused frame in range kept its device, or counted as a stroke given up");
  const auto rested = over.count();
  require(!hovering.apply(say("hover"), screen, t0 + penDeviceRest - std::chrono::milliseconds(1)) && over.count() == rested && over.opens == 1, "A device was made anew at once after a refusal");
  require(hovering.apply(say("hover"), screen, t0 + penDeviceRest) && over.opens == 2 && hovering.place() == Place::hovering, "The pen did not come back after the rest");
  // A refused keep-alive of a pen in range does the same.
  over.results = {ERROR_INVALID_PARAMETER};
  hovering.tick(t0 + penDeviceRest + std::chrono::seconds(1));
  require(hovering.place() == Place::away && over.drops == 2 && hovering.stats().devicesDropped == 2, "A refused keep-alive in range kept its device");
  // A device that is only busy to the end (ERROR_NOT_READY four times) stays.
  Fake slow; RemotePen waiting(slow.backend(), [] { return screen; }, false);
  slow.results = {ERROR_NOT_READY, ERROR_NOT_READY, ERROR_NOT_READY, ERROR_NOT_READY};
  require(!waiting.apply(say("hover"), screen, t0) && slow.drops == 0 && waiting.apply(say("hover"), screen, t0) && slow.opens == 1 && waiting.place() == Place::hovering, "A device that was only busy was dropped");
  // A device that cannot be made refuses the frame and is tried again later.
  Fake none; none.openFails = true;
  RemotePen later(none.backend(), [] { return screen; }, false);
  require(!later.apply(say("down"), screen, t0) && none.count() == 0 && later.stats().lastError == ERROR_NOT_SUPPORTED, "A frame was injected without a device");
  none.openFails = false;
  require(later.apply(say("down"), screen, t0) && none.opens == 2, "The device was not tried again");
  // release() with no pen injects nothing and makes no device.
  Fake idle; RemotePen quiet(idle.backend(), [] { return screen; }, false);
  quiet.release();
  require(idle.count() == 0 && idle.opens == 0, "An idle release touched the injection API");
}

struct Recorded { std::vector<INPUT> keys; std::vector<POINTER_PEN_INFO> pens; Place placeAtEnd = Place::away; };
Recorded runWorker(const std::string& startExtra, const std::vector<std::string>& inputs, bool stopAtEnd = true) {
  Recorded log; std::mutex mutex; Fake fake;
  {
    Agent agent([](const std::wstring&) {}, [](bool, std::vector<uint8_t>) {},
                [&](INPUT& value) -> UINT { std::lock_guard lock(mutex); log.keys.push_back(value); return 1U; }, [] { return screen; }, {}, fake.backend());
    agent.inputLatencyTestStream(JsonParser::parse(start(startExtra)), screen);
    for (const auto& input : inputs) agent.localControl(input);
    log.placeAtEnd = agent.penTestPlace();
    if (stopAtEnd) agent.localControl("{\"type\":\"session.stop\",\"sessionId\":\"" + session + "\"}");
  }
  std::lock_guard lock(fake.mutex); log.pens = fake.frames;
  return log;
}

void sessionGating() {
  const auto press = pen("down", 0.5, 0.5, ",\"pressure\":0.5");
  require(runWorker("", {press}).pens.empty(), "An ungranted session injected a pen");
  require(runWorker(",\"touchInputProtocol\":\"touch-input-v1\"", {press}).pens.empty(), "The touch grant injected a pen");
  require(runWorker(granted + ",\"mediaProtocol\":\"tracks-v1\"", {press}).pens.empty(), "Independent outputs injected a pen");
  const auto drawn = runWorker(granted, {pen("hover", 0.25, 0.25), press, pen("move", 0.25, 0.25)}, false);
  require(drawn.placeAtEnd == Place::down && drawn.pens.size() >= 4 && follows(drawn.pens, {{hoverFlags, 480, 270}, {downFlags, 960, 540}, {moveFlags, 480, 270}, {cancelFlags, 480, 270}}),
          "A granted session did not inject its frames");
  require(drawn.pens.back().pointerInfo.pointerFlags == cancelFlags, "Worker destruction did not abandon the stroke");
  // Keys keep working beside the pen; an input.reset (focus loss) takes the pen away.
  const auto reset = runWorker(granted, {press, R"({"type":"input","event":"key","vk":13,"scan":28,"down":true,"extended":false})", R"({"type":"input.reset"})"});
  require(reset.keys.size() == 2 && !(reset.keys[0].ki.dwFlags & KEYEVENTF_KEYUP) && (reset.keys[1].ki.dwFlags & KEYEVENTF_KEYUP), "Keys were not injected and released beside the pen");
  require(reset.placeAtEnd == Place::away && reset.pens.back().pointerInfo.pointerFlags == cancelFlags, "input.reset did not abandon the stroke");
  const auto inRange = runWorker(granted, {pen("hover"), R"({"type":"input.reset"})"});
  require(inRange.placeAtEnd == Place::away && inRange.pens.back().pointerInfo.pointerFlags == outFlags, "input.reset did not take a pen in range away");
  // session.stop (disconnect, session end) does as well.
  const auto stopped = runWorker(granted, {press, "{\"type\":\"session.stop\",\"sessionId\":\"" + session + "\"}"}, false);
  require(stopped.placeAtEnd == Place::away && stopped.pens.back().pointerInfo.pointerFlags == cancelFlags, "session.stop did not abandon the stroke");
  // A malformed frame injects nothing; a frame of another session is ignored.
  require(runWorker(granted, {pen("down", 1.5, 0.5)}).pens.empty(), "A malformed frame was injected");
  require(runWorker(granted, {R"({"type":"input","event":"pen","sessionId":"another","phase":"down","x":0.5,"y":0.5})"}).pens.empty(), "Another session's frame was injected");
}

// Another process injects from now on (system_input.hpp): a pen that was down here cannot go on there, so it ends
// here; the marked copy of a pen frame is never injected by the worker.
void handedOver() {
  Fake fake;
  RemoteInput input([](INPUT&) -> UINT { return 1; }, false, [] { return screen; }, {}, {}, fake.backend());
  input.area(screen);
  require(input.pen(JsonParser::parse(pen("down", 0, 1))) && input.penPlace() == Place::down, "The pen before the hand-over");
  require(input.aimed() && input.aimed()->x == 0 && input.aimed()->y == 1079, "A pen does not say where the client points");
  input.injectedElsewhere(JsonParser::parse(pen("move", 0.1, 0.9)));
  require(input.penPlace() == Place::away && fake.last().pointerInfo.pointerFlags == cancelFlags, "The pen that was down here did not end");
  const auto ended = fake.count();
  input.injectedElsewhere(JsonParser::parse(pen("up", 0.1, 0.9)));
  require(fake.count() == ended, "A pen that had ended was ended again");
  // The owner's own tick says a pen again (the SYSTEM injector runs no thread for it).
  require(input.pen(JsonParser::parse(pen("down"))), "A down after the hand-over");
  std::this_thread::sleep_for(penKeepAlivePeriod + std::chrono::milliseconds(20));
  const auto held = fake.count(); input.penTick();
  require(fake.count() == held + 1 && fake.last().pointerInfo.pointerFlags == moveFlags, "The owner's tick did not say the pen again");
  input.reset();
  require(input.penPlace() == Place::away, "reset() left the pen down");
}

// pen-button-drag-v1: a drag with the side button is the left mouse button's, its tap stays the pen's, and over Chromium a pen that touches
// nothing is the mouse.
void buttonDrag() {
  Fake fake; std::vector<INPUT> mouse; bool asMouse = true, chromium = true; LONG start = 10; std::vector<POINT> asked;
  RemoteInput input([&mouse](INPUT& value) -> UINT { mouse.push_back(value); return 1; }, false, [] { return screen; }, {}, {}, fake.backend());
  input.area(screen);
  const auto send = [&input](const char* phase, double x, double y, const std::string& extra = "") { return input.pen(JsonParser::parse(pen(phase, x, y, extra))); };
  const std::string held = ",\"pressure\":0.5,\"barrel\":true";
  const auto x = [](const INPUT& value) { return std::lround(double(value.mi.dx) * 1920 / 65536); };
  constexpr DWORD placed = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  const auto went = [&](LONG where) { return mouse.back().mi.dwFlags == placed && std::abs(x(mouse.back()) - where) <= 1; };
  const auto pressed = [&](const INPUT& value, LONG where) { return (value.mi.dwFlags & MOUSEEVENTF_LEFTDOWN) && (value.mi.dwFlags & placed) == placed && std::abs(x(value) - where) <= 1; };
  const auto letGo = [&](LONG where) { return (mouse.back().mi.dwFlags & MOUSEEVENTF_LEFTUP) && std::abs(x(mouse.back()) - where) <= 1 && !input.buttonHeld(); };
  // Without anyone who tells programs apart a pen is a pen.
  require(send("hover", 0.5, 0.5) && send("down", 0.5, 0.5, held) && fake.last().pointerInfo.pointerFlags == downFlags && fake.last().penFlags == PEN_FLAG_BARREL && send("up", 0.5, 0.5) && send("out", 0.5, 0.5) && mouse.empty(), "A pen with its button without the rule");
  input.penButton([&](POINT at) { asked.push_back(at); return PenButtonWay{asMouse ? start : 0, chromium}; });
  // A pen that touches nothing moves the mouse and is no pen for Windows.
  auto frames = fake.count();
  require(send("hover", 0.4, 0.5) && mouse.size() == 1 && went(768) && asked.size() == 1 && asked[0].x == 768 && asked[0].y == 540 && fake.count() == frames && input.penPlace() == Place::away, "The hovering pen was not the mouse");
  // The strokes above were the pen's own; a release that waits for them is looked at further down.
  std::this_thread::sleep_for(penMouseRest);
  // The drag: nothing until it has gone far enough, then the left button is down where the pen came down. No word of the pen in it.
  require(send("hover", 0.5, 0.5, ",\"barrel\":true") && send("down", 0.5, 0.5, held) && mouse.size() == 3 && went(960) && !input.buttonHeld(), "The drag did not wait");
  require(send("move", 0.504, 0.5, held) && mouse.size() == 3, "A hand that is not still was a drag");
  require(send("move", 0.55, 0.5, held) && mouse.size() == 5 && pressed(mouse[3], 960) && went(1055) && input.buttonHeld(), "The drag did not begin where the pen came down");
  require(send("move", 0.6, 0.5) && mouse.size() == 6 && send("up", 0.6, 0.5) && mouse.size() == 7 && letGo(1151) && !input.pending() && fake.count() == frames, "The drag's end, also with the button let go on the way");
  require(send("hover", 0.6, 0.5) && mouse.size() == 8 && went(1151) && fake.count() == frames, "The pen after the drag");
  // A tap with the button: the pen's own, at the place it came down; the pen that hovers on is taken away for the mouse.
  require(send("down", 0.5, 0.5, held) && send("move", 0.501, 0.501, held) && fake.count() == frames && send("up", 0.502, 0.5) && mouse.size() == 9 && fake.count() == frames + 3, "A tap with the button");
  require(fake.at(frames).pointerInfo.pointerFlags == hoverFlags && fake.at(frames + 1).pointerInfo.pointerFlags == downFlags && fake.at(frames + 1).penFlags == PEN_FLAG_BARREL && fake.at(frames + 1).pointerInfo.ptPixelLocation.x == 960 && fake.last().pointerInfo.pointerFlags == upFlags && fake.last().pointerInfo.ptPixelLocation.x == 960, "The tap was not the pen's with its button");
  require(send("hover", 0.6, 0.5) && fake.count() == frames + 4 && fake.last().pointerInfo.pointerFlags == outFlags && input.penPlace() == Place::away && went(1151), "The pen did not leave for the mouse");
  // A short drag right after the pen's own word lets go only once the program listens to the mouse again; later it lets go at once.
  const auto tapped = std::chrono::steady_clock::now();
  require(send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held) && input.buttonHeld() && std::chrono::steady_clock::now() - tapped < penMouseRest / 2 && send("up", 0.6, 0.5) && letGo(1151), "A drag right after a tap");
  require(mouse[mouse.size() - 2].mi.dwFlags == placed && std::abs(x(mouse[mouse.size() - 2]) - 1150) <= 1 && mouse[mouse.size() - 2].mi.dx != mouse.back().mi.dx, "No movement before the late release");
  const auto waited = std::chrono::steady_clock::now() - tapped; require(waited >= penMouseRest - std::chrono::milliseconds(60) && waited < penMouseRest + std::chrono::milliseconds(1500), "The release did not wait for the program");
  const auto again = std::chrono::steady_clock::now(); require(send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held) && send("up", 0.6, 0.5) && letGo(1151) && std::chrono::steady_clock::now() - again < penMouseRest / 2, "A later drag waited, too");
  // Movements that all came too early and a pen that then rested before it was lifted: a release alone would select nothing.
  require(send("down", 0.7, 0.5, ",\"pressure\":0.5") && send("up", 0.7, 0.5) && send("hover", 0.5, 0.5) && send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held), "The early drag");
  std::this_thread::sleep_for(penMouseRest + std::chrono::milliseconds(50));
  auto count = mouse.size(); require(send("move", 0.6, 0.5, held) && send("up", 0.6, 0.5) && mouse.size() == count + 3 && std::abs(x(mouse[count + 1]) - 1150) <= 1 && letGo(1151), "A late release without a movement the program heard");
  // Ended from elsewhere while the release waits: let go at once, and nothing after it.
  require(send("down", 0.7, 0.5, ",\"pressure\":0.5") && send("up", 0.7, 0.5) && send("hover", 0.5, 0.5) && send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held) && input.strokeHeld(), "The drag before the wait");
  { std::thread other([&input] { std::this_thread::sleep_for(std::chrono::milliseconds(150)); input.reset(); }); count = mouse.size(); require(send("up", 0.6, 0.5), "The lift"); other.join(); }
  require(mouse.size() == count + 1 && !input.buttonHeld() && !input.strokeHeld() && (mouse.back().mi.dwFlags & MOUSEEVENTF_LEFTUP), "A reset during the wait");
  // The hovering pen goes away: it had been the mouse, so Windows hears nothing of it.
  frames = fake.count(); count = mouse.size(); require(send("hover", 0.5, 0.5) && send("out", 0.5, 0.5) && fake.count() == frames && mouse.size() == count + 1, "The pen that went away");
  // A stroke that waits is one to be ended, too.
  require(send("down", 0.5, 0.5, held) && input.strokeHeld() && !input.pending() && input.penPlace() == Place::away, "The waiting stroke is not told"); input.reset(); require(!input.strokeHeld() && send("up", 0.5, 0.5) && fake.count() == frames, "A reset left the wait");
  // Without the button, with the eraser, with the button pressed only later, or over another program: the pen as it is.
  auto before = asked.size(), clicks = mouse.size();
  require(send("down", 0.5, 0.5, ",\"pressure\":0.5") && fake.last().pointerInfo.pointerFlags == downFlags && send("move", 0.7, 0.5, held) && fake.last().pointerInfo.pointerFlags == moveFlags && send("up", 0.7, 0.5) &&
          send("hover", 0.5, 0.5, ",\"eraser\":true") && fake.last().pointerInfo.pointerFlags == hoverFlags && send("down", 0.5, 0.5, held + ",\"eraser\":true") && fake.last().pointerInfo.pointerFlags == downFlags && send("up", 0.5, 0.5) && asked.size() == before, "A stroke that is none of the rule's");
  asMouse = false; require(send("hover", 0.5, 0.5) && fake.last().pointerInfo.pointerFlags == hoverFlags && send("down", 0.5, 0.5, held) && fake.last().pointerInfo.pointerFlags == downFlags && send("move", 0.7, 0.5, held) && send("up", 0.7, 0.5, held) && asked.size() == before + 2 && mouse.size() == clicks, "Over another program"); asMouse = true;
  // Over a program that is not Chromium's the hovering pen stays a pen. The drag takes it away and is the mouse's; the program hears the mouse
  // at once, so nothing waits, however soon after the pen's last word the drag ends.
  chromium = false; clicks = mouse.size(); frames = fake.count();
  require(send("hover", 0.5, 0.5, ",\"barrel\":true") && mouse.size() == clicks && fake.count() == frames + 1 && fake.last().pointerInfo.pointerFlags == hoverFlags && input.penPlace() == Place::hovering, "The hovering pen over another program");
  const auto began = std::chrono::steady_clock::now();
  require(send("down", 0.5, 0.5, held) && fake.last().pointerInfo.pointerFlags == outFlags && input.penPlace() == Place::away && mouse.size() == clicks + 1 && went(960) && !input.buttonHeld(), "The pen did not leave for the drag");
  require(send("move", 0.6, 0.5, held) && mouse.size() == clicks + 3 && pressed(mouse[clicks + 1], 960) && went(1151) && send("up", 0.6, 0.5) && mouse.size() == clicks + 4 && letGo(1151) && std::chrono::steady_clock::now() - began < penMouseRest / 2, "The drag over another program");
  frames = fake.count(); require(send("hover", 0.6, 0.5) && fake.count() == frames + 1 && fake.last().pointerInfo.pointerFlags == hoverFlags && mouse.size() == clicks + 4, "The pen after that drag");
  frames = fake.count(); require(send("down", 0.5, 0.5, held) && send("up", 0.5, 0.5) && fake.count() == frames + 4 && fake.at(frames).pointerInfo.pointerFlags == outFlags && fake.at(frames + 2).penFlags == PEN_FLAG_BARREL && fake.last().pointerInfo.pointerFlags == upFlags && !input.buttonHeld(), "The tap over another program");
  require(send("out", 0.5, 0.5), "The pen goes"); chromium = true;
  require(penButtonWay(POINT{-30000, -30000}).dragStart == 0, "No window, and yet a drag");
  // A window on a finer screen asks for more of a movement before it is a drag.
  start = 20; require(send("down", 0.5, 0.5, held) && send("move", 0.507, 0.5, held) && !input.buttonHeld() && send("move", 0.512, 0.5, held) && input.buttonHeld() && send("up", 0.512, 0.5) && letGo(983), "The distance a window asks for"); start = 10;
  // Taken away from the hand in the middle of a drag: nothing is dropped where the pen was, the button goes up where the drag began.
  require(send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held) && went(1151) && input.buttonHeld() && send("cancel", 0.6, 0.5) && letGo(960) && !input.strokeHeld() && send("up", 0.6, 0.5) && !input.buttonHeld(), "A cancelled drag dropped what it held");
  // A lift that got lost, a stroke given up, a reset, another process: the button never stays down.
  const auto drag = [&] { return send("down", 0.5, 0.5, held) && send("move", 0.6, 0.5, held) && input.buttonHeld(); };
  clicks = mouse.size(); require(drag() && send("hover", 0.2, 0.5) && mouse.size() == clicks + 5 && !input.buttonHeld() && (mouse[clicks + 3].mi.dwFlags & MOUSEEVENTF_LEFTUP) && std::abs(x(mouse[clicks + 3]) - 1151) <= 1 && went(384), "A lost lift");
  require(drag() && send("cancel", 0.6, 0.5) && letGo(960) && input.penPlace() == Place::away, "A drag given up");
  frames = fake.count(); clicks = mouse.size(); require(send("down", 0.5, 0.5, held) && send("cancel", 0.5, 0.5) && send("up", 0.5, 0.5) && mouse.size() == clicks + 1 && went(960) && fake.count() == frames, "A wait given up clicked");
  // The pen's own stroke whose lift got lost is given up, not lifted: that would be a tap.
  require(send("down", 0.5, 0.5, ",\"pressure\":0.5") && send("hover", 0.3, 0.5) && fake.last().pointerInfo.pointerFlags == cancelFlags && input.penPlace() == Place::away && went(576), "The pen's lost lift");
  require(drag(), "The drag before the reset"); input.reset(); require(!input.pending() && !input.buttonHeld() && (mouse.back().mi.dwFlags & MOUSEEVENTF_LEFTUP), "reset() left the button down");
  clicks = mouse.size(); require(send("move", 0.7, 0.5, held) && send("up", 0.7, 0.5) && mouse.size() == clicks, "A stroke that a reset had ended went on");
  require(drag(), "The drag before the hand-over"); input.injectedElsewhere(JsonParser::parse(pen("move", 0.1, 0.9)));
  require(letGo(960), "The button after the hand-over");
}

struct Bridge final : AgentBridge {
  std::vector<Json> controls;
  void start(const Json&, Send) override {}
  void control(const Json& value) override { controls.push_back(value); }
  void stop() override {}
  std::string capabilities() override { return "{\"service\":true}"; }
  void displayControl(const Json&, Send) override {}
};
void serviceForwarding() {
  Bridge bridge; Agent agent([](const std::wstring&) {}, &bridge); agent.publicationTestOpen();
  agent.localControl(start(granted));
  agent.localControl(pen("down", 0.125, 0.875, ",\"pressure\":0.25,\"tiltX\":10,\"tiltY\":-20,\"barrel\":true"));
  require(bridge.controls.size() == 1 && bridge.controls[0].get("event").string() == "pen" && !bridge.controls[0].get("sample").number(0), "The service changed or dropped a pen frame before its worker");
  const auto& sent = bridge.controls[0];
  require(sent.get("phase").string() == "down" && sent.get("x").number() == 0.125 && sent.get("y").number() == 0.875 && sent.get("pressure").number() == 0.25 && sent.get("tiltX").number() == 10 &&
          sent.get("tiltY").number() == -20 && sent.get("barrel").boolean(), "The frame was changed on the way");
}
}  // namespace

int main() {
  const struct { const char* name; void (*run)(); } cases[] = {{"validation", validation}, {"phases", phases}, {"origin", origin}, {"sequencing", sequencing}, {"attributes", attributes},
                                                                {"keep-alive", keepAlive}, {"failures", failures}, {"session-gating", sessionGating}, {"handed-over", handedOver}, {"button-drag", buttonDrag},
                                                                {"service-forwarding", serviceForwarding}};
  unsigned passed = 0, failed = 0;
  for (const auto& value : cases) try { value.run(); ++passed; } catch (const std::exception& error) { ++failed; std::cerr << value.name << ": " << error.what() << '\n'; }
  std::cout << "{\"kind\":\"pen-input-v1\",\"passed\":" << passed << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"productionAgent\":true,\"injector\":\"substituted\",\"osInputEmitted\":false}\n";
  return failed ? 1 : 0;
}
