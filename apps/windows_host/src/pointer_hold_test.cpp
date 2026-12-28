// pointer-hold-v1: the messages and records of held_input.hpp, and the service's part (pointer_hold.hpp) with a pipe of its
// own and a substituted mouse, injector and client: when the mouse and the injector are asked for, what the injector is
// told, that every report reaches the mouse whole and in order, and that nothing stays pressed whatever ends. Nothing is
// installed, attached or injected.
#include "pointer_hold.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "secure_desktop_transport.hpp"  // the injector's RecordWriter
#include "support.hpp"                   // WinHandle, randomName

namespace {
using namespace host;
using namespace host::held;
int failures = 0, checks = 0;
void expect(bool value, const char* what) { ++checks; if (!value) { ++failures; std::cerr << "FAIL: " << what << '\n'; } }
Json parsed(const std::string& text) { return JsonParser::parse(text); }
bool close(double a, double b) { return std::abs(a - b) < 1e-5; }

void messages() {
  const std::string start = R"({"type":"session.start","mode":"stream","sessionId":"s1","cursorProtocol":"cursor-v1","relativeMouseProtocol":"relative-mouse-v1","pointerHoldProtocol":"pointer-hold-v1")";
  expect(pointerHoldSessionRequested(parsed(start + "}")), "a granted stream may hold the pointer");
  expect(!pointerHoldSessionRequested(parsed(start + R"(,"mediaProtocol":"tracks-v1"})")), "independent outputs do not");
  for (const char* without : {R"({"type":"session.start","mode":"stream","cursorProtocol":"cursor-v1","relativeMouseProtocol":"relative-mouse-v1"})",
                              R"({"type":"session.start","mode":"stream","relativeMouseProtocol":"relative-mouse-v1","pointerHoldProtocol":"pointer-hold-v1"})",
                              R"({"type":"session.start","mode":"stream","cursorProtocol":"cursor-v1","pointerHoldProtocol":"pointer-hold-v1"})",
                              R"({"type":"session.start","mode":"stream","cursorProtocol":"cursor-v1","relativeMouseProtocol":"relative-mouse-v1","pointerHoldProtocol":"pointer-hold-v2"})"})
    expect(!pointerHoldSessionRequested(parsed(without)), "it takes the grant, the client's cursor and the movement");

  expect(pointerHoldRequest(parsed(R"({"type":"pointer.hold","on":true,"sessionId":"s1"})")) == true && pointerHoldRequest(parsed(R"({"type":"pointer.hold","on":false})")) == false, "the client's word is read");
  for (const char* bad : {R"({"type":"pointer.hold"})", R"({"type":"pointer.hold","on":1})", R"({"type":"pointer.hold","on":true,"device":true})", R"({"type":"pointer.held","on":true})", R"([1])"})
    expect(!pointerHoldRequest(parsed(bad)), "a malformed word is none");
  for (const HoldMessage hold : {HoldMessage{true, true}, HoldMessage{true, false}, HoldMessage{false, false}}) {
    const auto back = parseHold(parsed(holdJson(hold)));
    expect(back && back->on == hold.on && back->device == hold.device, "the service's word comes back as it went");
  }
  expect(!parseHold(parsed(R"({"type":"system.hold","on":true})")) && !parseHold(parsed(R"({"type":"pointer.hold","on":true,"device":true})")), "a client's word is not the service's");

  // The client's input as places on the desktop: the picture's first and last pixel are the outputs'.
  const RECT area{1920, 0, 1920 + 2560, 1440};
  const RemotePointerBounds bounds = [] { return RECT{0, 0, 1920 + 2560, 1440}; };
  const auto event = [&](const char* text) { return heldEvent(parsed(text), area, bounds); };
  auto move = event(R"({"type":"input","event":"move","x":0,"y":0})");
  expect(move && move->kind == Event::Kind::move && move->place == Spot{1920, 0}, "the first pixel");
  move = event(R"({"type":"input","event":"move","x":1,"y":1})");
  expect(move && move->place == Spot{1920 + 2559, 1439}, "the last pixel");
  for (int x = 0; x < 2560; x += 7) {
    const auto at = event(("{\"type\":\"input\",\"event\":\"move\",\"x\":" + std::to_string(double(x) / 2559) + ",\"y\":0.5}").c_str());
    if (!at || at->place->x != 1920 + x) { expect(false, "every pixel of the client is the same pixel of the desktop"); break; }
  }
  auto button = event(R"({"type":"input","event":"button","button":"x2","down":true,"x":0.5,"y":0.5})");
  expect(button && button->kind == Event::Kind::button && button->button == 16 && button->down && button->place, "a button at its place");
  button = event(R"({"type":"input","event":"button","button":"left","down":false})");
  expect(button && button->button == 1 && !button->down && !button->place, "a bare button");
  const auto wheel = event(R"({"type":"input","event":"wheel","delta":-240,"horizontal":true,"x":0.1,"y":0.1})");
  expect(wheel && wheel->kind == Event::Kind::wheel && wheel->delta == -240 && wheel->horizontal, "the tilted wheel");
  const auto relative = event(R"({"type":"input","event":"moveRelative","dx":-3,"dy":4})");
  expect(relative && relative->kind == Event::Kind::relative && relative->dx == -3 && relative->dy == 4 && !relative->place, "movement");
  for (const char* bad : {R"({"type":"input","event":"key","vk":65,"down":true})", R"({"type":"input","event":"move","x":1.2,"y":0})", R"({"type":"input","event":"move"})",
                          R"({"type":"input","event":"button","button":"sixth","down":true})", R"({"type":"input","event":"moveRelative","dx":0,"dy":0})", R"({"type":"input","event":"wheel","delta":"1"})"})
    expect(!event(bad), "what is not the pointer's, or malformed, is left to the ordinary way");
  expect(!heldEvent(parsed(R"({"type":"input","event":"move","x":0.5,"y":0.5})"), RECT{}, bounds), "without the picture's rectangle there is no place");
  const auto bare = withoutPlace(parsed(R"({"type":"input","event":"button","button":"left","down":true,"x":0.5,"y":0.5})"));
  expect(bare.get("button").string() == "left" && !std::get<Json::Object>(bare.value).contains("x") && !std::get<Json::Object>(bare.value).contains("y"), "the same button without its place");

  // How the pointer stands, in shares of the picture.
  Told told{false, {1920 + 1279, 720}, {1920, 0, 1920 + 2560, 1440}};
  auto at = standing(told, area, true);
  expect(at.device && !at.movement && close(at.x, 1279.0 / 2559) && close(at.y, 720.0 / 1439) && at.left == 0 && at.top == 0 && at.right == 1 && at.bottom == 1, "the whole picture");
  told.room = {0, 0, 1920 + 2560, 1440};
  at = standing(told, area, true);
  expect(at.left == 0 && at.right == 1 && at.bottom == 1, "a room larger than the picture is the whole picture");
  told.room = {1920 + 100, 200, 1920 + 1100, 700};
  at = standing(told, area, false);
  expect(!at.device && close(at.left, 100.0 / 2559) && close(at.right, 1099.0 / 2559) && close(at.top, 200.0 / 1439) && close(at.bottom, 699.0 / 1439), "a room inside it");
  told.room = {0, 0, 1000, 1000};
  at = standing(told, area, true);
  expect(at.left == 0 && at.right == 1 && at.top == 0 && at.bottom == 1, "a room beside the picture is none of the picture's");
  at = standing(told, RECT{}, true);
  expect(at.x == 0 && at.right == 1, "without the picture's rectangle the whole of it");
  const auto json = parsed(pointerHeldJson("s\"1", standing({true, {1920 + 2559, 0}, {}}, area, true)));
  expect(json.get("type").string() == "pointer.held" && json.get("sessionId").string() == "s\"1" && json.get("device").boolean() && json.get("movement").boolean() &&
         json.get("x").number() == 1 && json.get("y").number() == 0 && json.get("left").number() == 0 && json.get("right").number() == 1 && std::get<Json::Object>(json.value).size() == 10, "the client's message has its ten fields");

  // Records.
  Report report{5, -300, 32767, -2, 3};
  auto record = unpacked(packed(report).data());
  expect(record && record->kind == Record::Kind::report && record->report == reportBytes(report) && !record->whole && !record->alone, "a report comes back as its bytes");
  report.whole = true;
  record = unpacked(packed(report).data());
  expect(record && record->report == reportBytes(report) && record->whole && !record->alone, "and whether it goes out as it is");
  report.whole = false; report.alone = true;
  record = unpacked(packed(report).data());
  expect(record && !record->whole && record->alone, "and whether it stands alone");
  record = unpacked(packed(Standing{true, false, 0.25, 0.5, 0.1, 0.2, 0.9, 1}).data());
  expect(record && record->kind == Record::Kind::standing && record->standing.movement && !record->standing.device && record->standing.x == 0.25 && record->standing.bottom == 1, "so does how the pointer stands");
  record = unpacked(packed(Counts{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}).data());
  expect(record && record->kind == Record::Kind::counts && record->counts.reports == 1 && record->counts.slowestUs == 5 && record->counts.switches == 7 && record->counts.lateUs == 8 && record->counts.lagUs == 9 && record->counts.told == 10, "and the counts");
  Stay stay; stay.window = 5; stay.full = true; stay.speed = 42; stay.why = Stay::taken | Stay::still; for (size_t i = 0; i < Stay::numbers; ++i) stay.of[i] = double(i) + 1.75;
  stay.of[Stay::pixels] = 1e12;
  record = unpacked(packed(stay).data());
  expect(record && record->kind == Record::Kind::stay && record->stay.full && !record->stay.window && record->stay.speed == 42 && record->stay.why == 5 && record->stay.of[Stay::front] == 1 && record->stay.of[Stay::strays] == 9 && record->stay.of[Stay::ago] == 12 && record->stay.of[Stay::pixels] == 0xffffff, "and a window in front, in whole numbers, and no more than a record holds");
  auto odd = packed(report); odd[0] = 9;
  expect(!unpacked(odd.data()), "an unknown record is none");
  expect(!unpacked(packed(Standing{false, false, 1.5}).data()), "nor is a share outside the picture");
}

// The records' pipe as the service makes it, without its security (this test is no SYSTEM process).
struct Pipe { HANDLE read = nullptr; WinHandle write; };
Pipe pipe() {
  const std::wstring name = L"\\\\.\\pipe\\MultitapHost.PointerHoldTest." + std::to_wstring(GetCurrentProcessId()) + L"." + randomName();
  Pipe out;
  out.read = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 65536, 0, nullptr);
  out.write = WinHandle(CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
  if (out.read == INVALID_HANDLE_VALUE || out.write.value == INVALID_HANDLE_VALUE) throw std::runtime_error("pipe");
  return out;
}

struct World {
  std::mutex lock;
  std::vector<std::string> told;                      // to the injector
  std::vector<std::array<uint8_t, 7>> reports;        // to the mouse
  std::vector<bool> whole, alone;
  std::vector<Standing> standings;                    // to the client
  std::vector<std::pair<uint32_t, uint32_t>> records;
  std::vector<WindowRow> windows;
  std::atomic<int> asks{0}, starts{0}, releases{0};
  std::atomic<bool> mouse{false};
  PointerHold hold{PointerHold::Env{
      [this] { ++asks; }, [this] { return mouse.load(); },
      [this](const std::array<uint8_t, 7>& report, bool as, bool only) { std::lock_guard guard(lock); reports.push_back(report); whole.push_back(as); alone.push_back(only); },
      [this] { ++releases; }, [this] { ++starts; },
      [this](const std::string& message) { std::lock_guard guard(lock); told.push_back(message); },
      [this](const Standing& at) { std::lock_guard guard(lock); standings.push_back(at); },
      [this](uint32_t kind, uint32_t value) { std::lock_guard guard(lock); records.emplace_back(kind, value); },
      [this](const WindowRow& row) { std::lock_guard guard(lock); windows.push_back(row); }}};
  std::string last() { std::lock_guard guard(lock); return told.empty() ? std::string() : told.back(); }
  size_t seen() { std::lock_guard guard(lock); return reports.size(); }
  uint32_t recorded(uint32_t kind) { std::lock_guard guard(lock); for (const auto& [k, v] : records) if (k == kind) return v; return 0xffffffffu; }
};
bool soon(const std::function<bool()>& condition, int ms = 3000) {
  for (int waited = 0; waited < ms; waited += 2) { if (condition()) return true; Sleep(2); }
  return condition();
}

void service() {
  World w;
  const std::string off = holdJson({false, false}), ended = holdJson({false, true}), without = holdJson({true, false}), with = holdJson({true, true});
  w.hold.want(false);
  expect(!w.hold.on() && w.asks == 0 && w.starts == 0, "nobody holds the mouse: nothing is plugged in and nothing started");
  w.hold.want(true);
  expect(w.hold.on() && w.asks == 1 && w.starts == 1 && w.last() == without && !w.hold.served(), "the client holds the mouse: the USB mouse and the injector are asked for, and it is held without them meanwhile");
  auto first = pipe();
  w.hold.attach(first.read);
  expect(w.hold.served(), "the injector's records are read");
  w.hold.failed();
  { std::lock_guard guard(w.lock); expect(w.standings.empty(), "a launch that failed beside a running injector is nothing to the client"); }
  w.mouse = true;
  expect(soon([&] { return w.last() == with; }), "Windows reads the mouse: the injector is told");
  {
    secure::entry::RecordWriter writer(first.write.value);
    LARGE_INTEGER frequency{}, from{}, to{};
    QueryPerformanceFrequency(&frequency);
    std::vector<double> took;
    for (int i = 1; i <= 500; ++i) {
      const auto bytes = packed(Report{uint8_t(i % 32), i, -i, 0, 0});
      QueryPerformanceCounter(&from);
      if (!writer.write(bytes.data(), uint32_t(bytes.size()))) break;
      while (w.seen() < size_t(i)) { QueryPerformanceCounter(&to); if ((to.QuadPart - from.QuadPart) > frequency.QuadPart) break; YieldProcessor(); }
      QueryPerformanceCounter(&to);
      took.push_back(double(to.QuadPart - from.QuadPart) * 1e6 / double(frequency.QuadPart));
    }
    std::lock_guard guard(w.lock);
    bool right = w.reports.size() == 500;
    for (int i = 1; right && i <= 500; ++i) right = w.reports[size_t(i - 1)] == reportBytes(Report{uint8_t(i % 32), i, -i, 0, 0});
    expect(right, "every report reaches the mouse whole, in order and once");
    std::sort(took.begin(), took.end());
    if (!took.empty()) std::cout << "a report from the injector to the mouse: median " << took[took.size() / 2] << " us, p99 " << took[took.size() * 99 / 100] << " us\n";
  }
  {
    // A burst, and records that arrive in pieces.
    secure::entry::RecordWriter writer(first.write.value);
    std::vector<uint8_t> many;
    for (int i = 0; i < 300; ++i) { const auto bytes = packed(Report{0, 1, i, 0, 0, i % 3 == 0, i % 7 == 0}); many.insert(many.end(), bytes.begin(), bytes.end()); }
    size_t at = 0;
    for (size_t size : {size_t(10), size_t(100), size_t(64), size_t(1)}) { (void)writer.write(many.data() + at, uint32_t(size)); at += size; Sleep(3); }
    (void)writer.write(many.data() + at, uint32_t(many.size() - at));
    expect(soon([&] { return w.seen() == 800; }), "a burst in pieces arrives whole");
    std::lock_guard guard(w.lock);
    bool right = w.reports.size() == 800;
    for (int i = 0; right && i < 300; ++i) right = w.reports[size_t(500 + i)] == reportBytes(Report{0, 1, i, 0, 0}) && w.whole[size_t(500 + i)] == (i % 3 == 0) && w.alone[size_t(500 + i)] == (i % 7 == 0);
    expect(right, "and in order");
  }
  {
    secure::entry::RecordWriter writer(first.write.value);
    const auto bytes = packed(Standing{true, true, 0.5, 0.25, 0, 0, 1, 1});
    (void)writer.write(bytes.data(), uint32_t(bytes.size()));
    expect(soon([&] { std::lock_guard guard(w.lock); return w.standings.size() == 1 && w.standings[0].movement && w.standings[0].y == 0.25; }), "how the pointer stands reaches the client");
  }
  w.mouse = false;
  expect(soon([&] { return w.last() == without; }) && w.asks >= 2, "the mouse is gone: the injector is told, and it is asked for again");
  w.mouse = true;
  expect(soon([&] { return w.last() == with; }), "and there again");
  w.hold.want(true);
  expect(w.last() == with && w.starts == 1, "the same word again is passed on (it is answered), and starts nothing");
  w.hold.want(false);
  expect(!w.hold.on() && w.last() == ended, "the client lets go; the mouse is still there for the button that is down");
  const int asks = w.asks;
  w.mouse = false;
  expect(soon([&] { return w.last() == off; }) && w.asks == asks, "it goes: the injector is told, for that button, and nobody asks for the mouse");
  w.mouse = true;
  Sleep(120);
  expect(w.last() == off, "one that comes while nobody holds is nobody's concern");
  w.hold.want(true);
  expect(w.last() == with && w.starts == 1, "held again through the same injector");
  // The client is away: nobody holds the mouse until it says so again.
  w.hold.away();
  expect(!w.hold.on() && w.last() == off, "while the client is away the mouse is let go");
  size_t before = 0;
  { std::lock_guard guard(w.lock); before = w.told.size(); }
  w.hold.away();
  { std::lock_guard guard(w.lock); expect(w.told.size() == before, "said once"); }
  w.hold.want(true);
  // The injector ends (a lock, a crash): its buttons go up, and the client that still holds gets another one.
  {
    secure::entry::RecordWriter writer(first.write.value);
    const auto bytes = packed(Counts{100, 50, 7, 1, 900, 2, 3, 400, 5000, 90});
    (void)writer.write(bytes.data(), uint32_t(bytes.size()));
    Stay game; game.full = true; game.speed = 42; game.why = Stay::putBack | Stay::still; game.of = {264, 1, 3, 250, 6, 2, 900, 880, 41, 5200, 3100, 7};
    const auto stay = packed(game);
    (void)writer.write(stay.data(), uint32_t(stay.size()));
  }
  first.write = WinHandle();
  expect(soon([&] { return w.starts == 2; }) && w.releases == 1, "an injector that ended holds no button, and another one is asked for");
  auto second = pipe();
  w.hold.attach(second.read);
  {
    secure::entry::RecordWriter writer(second.write.value);
    const auto bytes = packed(Counts{11, 5, 1, 0, 1500, 0, 1, 300, 6000, 10});
    (void)writer.write(bytes.data(), uint32_t(bytes.size()));
    // More windows than a stream may record.
    for (int i = 0; i < 20; ++i) { Stay each; each.of[Stay::front] = 2e6 + i; each.of[Stay::sent] = i; const auto stay = packed(each); (void)writer.write(stay.data(), uint32_t(stay.size())); }
  }
  // A record that is none: this injector's word counts no more.
  {
    secure::entry::RecordWriter writer(second.write.value);
    std::array<uint8_t, recordBytes> odd{};
    odd[0] = 77;
    (void)writer.write(odd.data(), uint32_t(odd.size()));
  }
  expect(soon([&] { return w.releases == 2 && w.starts == 3; }), "a record nobody knows ends the injector's word");
  auto third = pipe();
  w.hold.attach(third.read);
  const auto from = GetTickCount64();
  w.hold.close();
  expect(GetTickCount64() - from < 1000 && w.releases == 3 && !w.hold.on(), "the stream's end waits for nobody and leaves no button down");
  expect(w.recorded(record246Holds) == (3u | 1u << 20) && w.recorded(record246HeldReports) == 111 && w.recorded(record246HeldPlaces) == 55 && w.recorded(record246HeldSecond) == 8 &&
         w.recorded(record246HeldMissed) == 1 && w.recorded(record246HeldSlowest) == 1500 && w.recorded(record246HeldSilent) == 2 && w.recorded(record246HeldSwitches) == 4 &&
         w.recorded(record246HeldLate) == 400 && w.recorded(record246HeldLag) == 6000 && w.recorded(record246HeldTold) == 100, "the counts of all its injectors are recorded");
  {
    std::lock_guard guard(w.lock);
    WindowRow game; game.value = 264u | 1u << 20; game.expected = 900; game.items = 880; game.width = 5200; game.height = 3100; game.missing = 6; game.missingOwned = 250; game.dropped = 1; game.kib = 3; game.fallback = 2; game.cause = 41; game.format = 42 | 6 << 6; game.stale = 7;
    std::vector<WindowRow> wanted{game};
    for (uint32_t i = 0; i + 1 < PointerHold::staysMost; ++i) { WindowRow each; each.value = 0xfffffu; each.expected = i; wanted.push_back(each); }
    expect(w.windows == wanted, "each window in front has one row, with all its numbers, and a stream no more than it may");
  }
  size_t records = 0;
  { std::lock_guard guard(w.lock); records = w.records.size() + w.windows.size(); }
  w.hold.close();
  { std::lock_guard guard(w.lock); expect(w.records.size() + w.windows.size() == records, "once"); }
  w.hold.want(true);
  expect(!w.hold.on() && w.starts == 3, "after its end nothing is held");
  auto late = pipe();
  w.hold.attach(late.read);
  const char byte = 0;
  DWORD written = 0;
  OVERLAPPED operation{};
  expect(!WriteFile(late.write.value, &byte, 1, &written, &operation) && GetLastError() == ERROR_NO_DATA, "a pipe that comes late is closed");
}

void limits() {
  // A stream that never held the mouse records nothing.
  { World w; w.hold.want(false); w.hold.close(); expect(w.records.empty() && w.windows.empty(), "never held: nothing recorded"); }
  // Injectors that end at once are not started without end.
  World w;
  w.hold.want(true);
  for (int i = 0; i < 20; ++i) {
    const int before = w.starts;
    auto each = pipe();
    w.hold.attach(each.read);
    each.write = WinHandle();
    if (!soon([&] { return w.starts > before; }, 300)) break;
  }
  expect(w.starts == int(PointerHold::startLimit), "a stream starts its injector so often and no more");
  const auto movement = [&](size_t times) { return soon([&] { std::lock_guard guard(w.lock); return w.standings.size() == times && w.standings.back().movement && !w.standings.back().device && w.standings.back().right == 1; }); };
  expect(movement(1), "without an injector the client goes on with movement");
  w.hold.want(true);
  expect(w.starts == int(PointerHold::startLimit) && movement(2), "whoever asks, and it is answered");
  w.hold.want(false);
  w.hold.failed();
  expect(movement(2), "nobody holds the mouse: nothing is told");
  w.hold.close();
  expect(w.recorded(record246Holds) == 1, "held without the USB mouse");
  // An injector that cannot be started: the client is told at once, each time it asks.
  {
    World none;
    none.hold.want(true);
    none.hold.failed();
    std::lock_guard guard(none.lock);
    expect(none.standings.size() == 1 && none.standings[0].movement && !none.standings[0].device && none.starts == 1, "an injector that could not be started: movement");
  }
  // A pipe nobody reads: the writer says so, and the injector ends by it.
  {
    auto each = pipe();
    secure::entry::RecordWriter writer(each.write.value), none(nullptr);
    const auto bytes = packed(Report{1, 1, 1, 0, 0});
    expect(!writer.broken() && !none.write(bytes.data(), uint32_t(bytes.size())) && !none.broken(), "a writer begins whole, and one without a pipe is not broken");
    CloseHandle(each.read);
    expect(!writer.write(bytes.data(), uint32_t(bytes.size())) && writer.broken(), "a pipe without a reader is broken");
  }
  // A service runs for months: a stream's hold leaves no handle behind.
  {
    DWORD before = 0, after = 0;
    { World warm; warm.hold.want(true); warm.hold.close(); }
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (int i = 0; i < 200; ++i) { World each; each.hold.want(true); each.hold.close(); }
    GetProcessHandleCount(GetCurrentProcess(), &after);
    expect(after <= before + 5, "a stream's hold leaves handles behind");
  }
  // Two threads at once: the client's word and the stream's end.
  for (int round = 0; round < 40; ++round) {
    World race;
    race.mouse = true;
    auto each = pipe();
    race.hold.want(true);
    race.hold.attach(each.read);
    std::thread client([&] { for (int i = 0; i < 200; ++i) { race.hold.want(i % 3 != 0); if (i % 7 == 0) race.hold.away(); } });
    std::thread injector([&] { secure::entry::RecordWriter writer(each.write.value); const auto bytes = packed(Report{1, 1, 1, 0, 0}); for (int i = 0; i < 200; ++i) if (!writer.write(bytes.data(), uint32_t(bytes.size()))) break; });
    race.hold.close();
    client.join();
    injector.join();
    if (race.hold.on() || race.releases < 1) { expect(false, "the end of a stream in the middle of everything"); break; }
  }
  ++checks;
}
}  // namespace

int main() {
  try {
    messages();
    service();
    limits();
  } catch (const std::exception& error) {
    std::cerr << "pointer hold: " << error.what() << '\n';
    return 1;
  }
  if (failures) { std::cerr << failures << " failure(s) of " << checks << " checks\n"; return 1; }
  std::cout << "pointer hold: ok (" << checks << " checks)\n";
  return 0;
}
