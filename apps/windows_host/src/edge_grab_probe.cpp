// edge_grab_probe: this Host's own look and drag (edge_grab.hpp and the injector of agent.hpp, exactly as a stream's worker
// has them) driven by lines of text, for tools/probes/edge. It puts a real finger and a real mouse on the desktop it runs on:
// for GitHub's machines, never for one that somebody uses.
//   down X Y | move X Y | up X Y | cancel | rest MS      the finger, desktop pixels
//   ask X Y W H                                          the client's question; answers with one line: what was found, and in how many ms
//   take | reset | quit
//   wait MS | aside PX                                   from now on so long between the end of the touch and the button; the touch goes so far aside (-1, and at the beginning: as the Host does)
//   stay 0|1                                             1: the mouse stays on a line that was found, until the finger goes on (the Host brings it back at once)
#include "agent.hpp"
#include <iostream>
using namespace host;
int main() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const RECT area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
  RemoteInput input(true); input.area(area); int wait = -1, aside = -1, stay = 0; std::atomic<bool> there{false};
  std::mutex mutex; std::optional<edge::Line> found; std::string tries;  // where the mouse asked, and what the cursor said there
  edge::Env env = edge::native::env();
  env.resting = [&](uint64_t token) { return input.edgeResting(token); };
  std::chrono::steady_clock::time_point began; const auto since = [&] { return "@" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()); };
  env.hover = [&](uint64_t token, const std::vector<POINT>& moves, bool chromium) { tries += " " + std::to_string(moves.back().x) + "," + std::to_string(moves.back().y) + since(); return input.edgeHover(token, moves, chromium); };
  env.cursor = [&, last = HCURSOR{}]() mutable {
    const auto way = edge::native::cursorOf(true); CURSORINFO info{sizeof(CURSORINFO)};
    if (GetCursorInfo(&info) && info.hCursor != last) { last = info.hCursor; ICONINFOEXW icon{sizeof(ICONINFOEXW)}; std::ostringstream said; said << "=" << info.flags << "/" << std::hex << uintptr_t(last) << std::dec; if (last && GetIconInfoExW(last, &icon)) { said << "#" << icon.wResID; DeleteObject(icon.hbmMask); if (icon.hbmColor) DeleteObject(icon.hbmColor); } said << "(" << int(edge::cursorWay(last)) << ")"; tries += said.str() + since(); }
    return way;
  };
  env.back = [&](uint64_t token) { if (!there) input.edgeBack(token); };
  env.found = [&](uint64_t token, const edge::Line& line) { auto mine = line; if (wait >= 0) mine.wait = wait; if (aside >= 0) mine.aside = aside; return input.edgeFound(token, mine); };
  env.answer = [&](const edge::Asked&, const edge::Line& line) { std::lock_guard lock(mutex); found = line; };
  edge::Look look(env);
  const auto share = [&](double x, double y) { std::ostringstream out; out.precision(17); out << "\"x\":" << x / (area.right - 1) << ",\"y\":" << y / (area.bottom - 1); return out.str(); };
  const auto finger = [&](const char* phase, double x, double y) { return input.touch(JsonParser::parse(std::string("{\"type\":\"input\",\"event\":\"touch\",\"contacts\":[{\"id\":3,\"phase\":\"") + phase + "\"," + share(x, y) + "}]}")); };
  std::cout << "ready " << area.right << "x" << area.bottom << std::endl;
  double lastX = 0, lastY = 0;
  for (std::string line; std::getline(std::cin, line);) {
    std::istringstream in(line); std::string word; in >> word; double x = 0, y = 0;
    if (word == "quit") break;
    if (word == "down" || word == "move" || word == "up") { in >> x >> y; lastX = x; lastY = y; const bool sent = finger(word.c_str(), x, y); if (!sent) std::cout << "refused " << line << " error " << input.touchStats().lastError << std::endl; continue; }
    if (word == "cancel") { (void)finger("cancel", lastX, lastY); continue; }
    if (word == "rest") { int ms = 0; in >> ms; std::this_thread::sleep_for(std::chrono::milliseconds(ms)); continue; }
    if (word == "reset") { input.reset(); continue; }
    if (word == "wait") { in >> wait; continue; }
    if (word == "aside") { in >> aside; continue; }
    if (word == "stay") { in >> stay; there = stay != 0; continue; }
    if (word == "take") { std::cout << (input.edgeTake(JsonParser::parse(R"({"type":"input","event":"edgeTake","id":3})")) ? "taken" : "not taken") << std::endl; continue; }
    if (word != "ask") { std::cout << "? " << line << std::endl; continue; }
    double w = 0, h = 0; in >> x >> y >> w >> h;
    { std::lock_guard lock(mutex); found.reset(); } tries.clear();
    const auto before = look.counts(); std::ostringstream question; question.precision(17);
    question << "{\"type\":\"input\",\"event\":\"edge\",\"id\":3," << share(x, y) << ",\"w\":" << w / (area.right - 1) << ",\"h\":" << h / (area.bottom - 1) << '}';
    auto asked = input.edgeAsked(JsonParser::parse(question.str()));
    if (!asked) { std::cout << "no question" << std::endl; continue; }
    const auto from = std::chrono::steady_clock::now(); began = from; look.ask(*asked); edge::Counts after;
    const auto done = [](const edge::Counts& c) { return c.borders + c.lines + c.none + c.ended; };
    do { std::this_thread::sleep_for(std::chrono::milliseconds(1)); after = look.counts(); } while (done(after) == done(before) && std::chrono::steady_clock::now() - from < std::chrono::seconds(3));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
    std::lock_guard lock(mutex);
    if (!found) { std::cout << "none ms " << ms << " hovers " << after.hovers - before.hovers << (after.ended != before.ended ? " ended" : "") << " tries" << tries << std::endl; continue; }
    std::cout << (found->way == edge::Way::upright ? "upright" : found->way == edge::Way::level ? "level" : "corner") << " press " << found->press.x << " " << found->press.y << " shown " << found->shown.left << " " << found->shown.top << " " << found->shown.right << " " << found->shown.bottom
              << " ms " << ms << " hovers " << after.hovers - before.hovers << (found->border ? " border" : "") << (found->chromium ? " chromium" : "") << (found->aside ? " aside" : "") << " tries" << tries << std::endl;
  }
  input.reset();
  return 0;
}
