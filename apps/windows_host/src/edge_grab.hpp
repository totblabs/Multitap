#pragma once
// edge-grab-v1 (docs/remote-session-protocol.md "Edges by finger"): a finger near the line between two panes, or near the
// border of a window, drags that line.
//
// Windows takes a finger for the one pixel in its middle, and such a line is four or five pixels wide. So while a finger
// rests, the client asks whether a line that can be dragged is near, and this Host looks: the border of a window is asked
// of the window itself (WM_NCHITTEST); any other line must be seen in the picture (a long straight edge near the finger) and
// is asked about with the mouse, which goes there for a moment: a program that lets a line be dragged shows the cursor for
// it. When the finger then moves across the line, its touch is taken back and goes on as the left mouse button on the line.
//
// Measured on Windows Server 2022, 2025 and Windows 11 (GitHub's machines, 2027-01-02, tools/probes/edge):
// - Window borders answer from 1 pixel inside to 6 outside of the edge that shows, in every program; Whale's on Windows Server 2022
//   at the last pixel that shows alone (a window of its shadow lies around it).
// - Explorer, regedit and WinForms show their cursor 0 to 6 ms after one movement of the mouse, also while a finger rests.
//   WPF does not answer while a finger is down, nor for half a second after it: not found.
// - Firefox's pages are left out: beside a list they never saw the mouse while a finger was down. They keep the plain touch.
// - Chromium (Edge, Whale, VS Code) passes over the mouse for 500 ms after a finger's last word: over what stands at the cursor's
//   own place when the program reads it, unless it is older than that word. Every word of a mouse has a time, so the mouse's here
//   carry the one just before the finger came down (earlier), and one movement is heard at once: 160 times of 160 after 2 to 4 ms, in
//   windows of every size, at 100 and at 150 %. Before, sixty movements to and fro in one call were to get through by chance; they
//   did on a small desktop, and hardly half of them on a large one at 150 %.
// - Taps and swipes do the same with such a look as without. So does a long press: a finger that rests for about a second in a page has
//   a word chosen by the browser before it drags the line (which goes right), and Edge then opens its small menu for that word.
// - Chromium puts the cursor away while a finger is down. With the first movement the one from before stands there again, until the
//   page has answered (up to 55 ms): in VS Code the line dragged a moment ago was "found" 12 pixels beside it.
// - Chromium and Firefox take a touch that is taken back for one that was lifted: whatever is below a finger that did not move
//   is clicked. So over a browser the touch first goes aside, farther than a tap may, and rests there until it is no swipe.
// - Where a program leaves touches to Windows (Firefox, the parts of a window that Whale draws itself), Windows puts the mouse at the
//   touch's last place some ms after the touch has ended, and the button went down there. And on a slow machine a page heard of the
//   button before the end of the touch. 60 ms between the two cure both (borders of Firefox: 0 of 4 without, 16 of 16 with them).
// The mouse never goes across a line if that can be helped (Shown::tries), and never into another window, so that nothing
// that stays open only while the mouse is over it closes under the finger.
#include "cursor_channel.hpp"
#include "pen_input.hpp"
#include "support.hpp"
#include "touch_input.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace host::edge {
inline constexpr const char* edgeGrabProtocol = "edge-grab-v1";
inline constexpr uint32_t edgeGrabAction = 315;  // hostAction
// The client is told of a line only with the touches it is about.
inline bool edgeGrabSessionRequested(const Json& start) {
  return touchInputSessionRequested(start) && start.get("edgeGrabProtocol").string() == edgeGrabProtocol;
}

// ---- The client's words ------------------------------------------------------------------------------------------------
// {"type":"input","event":"edge","id","x","y","w","h"}: this contact rests there; how far from it a line may be, in shares
// of the picture. {"type":"input","event":"edgeTake","id"}: it now drags the line this Host named. (sessionId: the service's.)
struct Question { uint32_t id = 0; double x = 0, y = 0, w = 0, h = 0; };
namespace detail {
inline std::optional<double> share(const Json& value) {
  const auto* number = std::get_if<double>(&value.value);
  return number && std::isfinite(*number) && *number >= 0 && *number <= 1 ? std::optional{*number} : std::nullopt;
}
inline std::optional<uint32_t> contact(const Json& value) {
  const auto* number = std::get_if<double>(&value.value);
  return number && *number >= 0 && *number <= 2147483647.0 && std::floor(*number) == *number ? std::optional{uint32_t(*number)} : std::nullopt;
}
inline bool fields(const Json& message, const char* event, std::initializer_list<std::string_view> known) {
  const auto* all = std::get_if<Json::Object>(&message.value);
  if (!all || message.get("type").string() != "input" || message.get("event").string() != event) return false;
  for (const auto& [key, item] : *all) {
    (void)item;
    if (key != "type" && key != "event" && key != "sessionId" && std::find(known.begin(), known.end(), key) == known.end()) return false;
  }
  return true;
}
}  // namespace detail
inline std::optional<Question> question(const Json& message) {
  if (!detail::fields(message, "edge", {"id", "x", "y", "w", "h"})) return {};
  const auto id = detail::contact(message.get("id"));
  const auto x = detail::share(message.get("x")), y = detail::share(message.get("y")), w = detail::share(message.get("w")), h = detail::share(message.get("h"));
  if (!id || !x || !y || !w || !h || *w <= 0 || *h <= 0) return {};
  return Question{*id, *x, *y, *w, *h};
}
inline std::optional<uint32_t> taken(const Json& message) {
  return detail::fields(message, "edgeTake", {"id"}) ? detail::contact(message.get("id")) : std::nullopt;
}

// ---- A line ------------------------------------------------------------------------------------------------------------
// How it stands. It is dragged across itself; the corner of a window any way.
enum class Way : uint8_t { none, upright, level, corner };
struct Line {
  Way way = Way::none;
  // Where the mouse takes it (a window's border is taken outside of the edge that shows), and what the user sees of it:
  // left = right for an upright line, top = bottom for a level one, and for a corner the two edges that meet in `corner`.
  POINT press{};
  RECT shown{};
  POINT corner{};
  // A line inside a window of Chromium: the mouse gets through to it only in Chromium's way for a while (see above).
  bool chromium = false;
  bool border = false;
  // From the finger to what is seen of it, desktop pixels.
  double away = 0;
  // The finger is over a browser: how far its touch goes aside before it is taken back, desktop pixels.
  int aside = 0;
  // And how long the button waits for the end of that touch, ms.
  int wait = 0;
};
// {"type":"edge.line",...} in shares of the picture, as the client's own places are (touchInputPoint backwards).
inline std::string answer(const std::string& session, uint32_t id, const Line& line, const RECT& area) {
  const double width = double(int64_t(area.right) - area.left - 1), height = double(int64_t(area.bottom) - area.top - 1);
  const auto across = [&](LONG x) { return std::clamp(double(x - area.left) / width, 0.0, 1.0); };
  const auto down = [&](LONG y) { return std::clamp(double(y - area.top) / height, 0.0, 1.0); };
  const POINT at = line.way == Way::corner ? line.corner
      : line.way == Way::upright ? POINT{line.shown.left, std::clamp(line.press.y, line.shown.top, line.shown.bottom)}
                                 : POINT{std::clamp(line.press.x, line.shown.left, line.shown.right), line.shown.top};
  std::ostringstream out; out.precision(17);
  out << "{\"type\":\"edge.line\",\"sessionId\":" << jsonQuote(session) << ",\"id\":" << id << ",\"x\":" << across(at.x) << ",\"y\":" << down(at.y) << ",\"left\":" << across(line.shown.left)
      << ",\"top\":" << down(line.shown.top) << ",\"right\":" << across(line.shown.right) << ",\"bottom\":" << down(line.shown.bottom) << '}';
  return out.str();
}

// ---- What a cursor says ------------------------------------------------------------------------------------------------
// Whether a cursor's picture is the one for dragging a line: an arrow head at both ends of one axis, each with a shaft, and
// the same picture in a mirror both ways. Every program may bring its own (Explorer's, regedit's, Chromium's and Office's
// are all different ones). Right for each of 255 cursors out of Windows, Edge, Whale, VS Code and Excel at 32, 48 and 64
// pixels: the 25 for dragging a line, and none of the others (two of Excel's only at 64 pixels).
inline Way cursorPictureWay(int width, int height, const std::function<bool(int, int)>& ink) {
  int left = width, right = -1, top = height, bottom = -1;
  for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) if (ink(x, y)) { left = std::min(left, x); right = std::max(right, x); top = std::min(top, y); bottom = std::max(bottom, y); }
  if (right < 0) return Way::none;
  const int across = right - left + 1, down = bottom - top + 1;
  if (std::max(across, down) < 9) return Way::none;
  const auto at = [&](int x, int y) { return x >= left && x <= right && y >= top && y <= bottom && ink(x, y); };
  // One pixel of play: the middle of a picture with an even number of pixels lies between two of them.
  const auto mirrored = [&](bool sideways) {
    int all = 0; std::array<int, 3> same{};
    for (int y = top; y <= bottom; ++y) for (int x = left; x <= right; ++x) if (at(x, y)) {
      ++all;
      for (int play = -1; play <= 1; ++play) if (at(sideways ? left + right - x + play : x, sideways ? y : top + bottom - y + play)) ++same[size_t(play + 1)];
    }
    return *std::max_element(same.begin(), same.end()) * 5 >= all * 4;
  };
  if (!mirrored(true) || !mirrored(false)) return Way::none;
  // An arrow head from either end of an axis: one piece and narrow at the tip, widest soon after, then a thinner shaft.
  const auto arrows = [&](bool sideways) {
    const int size = sideways ? across : down, other = sideways ? down : across, half = size / 2;
    const auto head = [&](bool behind) {
      const auto of = [&](int n, int m) { const int place = behind ? size - 1 - n : n; return sideways ? at(left + place, top + m) : at(left + m, top + place); };
      std::vector<int> thick(size_t(half), 0);
      for (int n = 0; n < half; ++n) for (int m = 0; m < other; ++m) thick[size_t(n)] += of(n, m) ? 1 : 0;
      int pieces = 0; for (int m = 0; m < other; ++m) if (of(0, m) && !(m && of(0, m - 1))) ++pieces;
      int widest = 0; for (int n = 0; n < int(std::ceil(half * 0.62)); ++n) if (thick[size_t(n)] > thick[size_t(widest)]) widest = n;
      const double most = thick[size_t(widest)];
      if (pieces != 1 || widest < 1 || most < 5 || thick[0] > std::max(3.0, most * 0.45)) return false;
      int low = thick[size_t(widest)], shaft = 0; bool whole = true;
      for (int n = widest + 1; n < half; ++n) { low = std::min(low, thick[size_t(n)]); whole = whole && thick[size_t(n)] > 0; if (whole && thick[size_t(n)] <= most * 0.6) ++shaft; }
      return low <= most * 0.72 && shaft >= 1;
    };
    return head(false) && head(true);
  };
  const bool sideways = arrows(true), upAndDown = arrows(false);
  return sideways == upAndDown ? Way::none : sideways ? Way::upright : Way::level;
}
inline Way shapeWay(const cursor::Shape& shape) {
  const size_t stride = cursor::maskStride(shape.width);
  const auto bit = [&](int x, int y) { return (shape.mask[size_t(y) * stride + size_t(x) / 8] >> (7 - x % 8) & 1) != 0; };
  bool alpha = false;
  for (size_t i = 3; i < shape.colour.size(); i += 4) if (shape.colour[i]) { alpha = true; break; }
  return cursorPictureWay(shape.width, shape.height, [&](int x, int y) {
    // Drawn: what does not leave the screen as it is (AND 1 with XOR 0). A cursor with an alpha channel says so there.
    if (shape.format == cursor::Format::monochrome) return !bit(x, y) || bit(x, y + shape.height);
    const uint8_t* pixel = shape.colour.data() + (size_t(y) * shape.width + size_t(x)) * 4;
    return alpha ? pixel[3] >= 64 : !bit(x, y) || pixel[0] || pixel[1] || pixel[2];
  });
}
// Windows' own cursors are known by their handle. Anything else is looked at.
inline Way cursorWay(HCURSOR handle) {
  if (!handle) return Way::none;
  if (handle == LoadCursorW(nullptr, IDC_SIZEWE)) return Way::upright;
  if (handle == LoadCursorW(nullptr, IDC_SIZENS)) return Way::level;
  for (const LPCWSTR other : {IDC_ARROW, IDC_IBEAM, IDC_HAND, IDC_WAIT, IDC_APPSTARTING, IDC_CROSS, IDC_SIZEALL, IDC_SIZENWSE, IDC_SIZENESW, IDC_NO}) if (handle == LoadCursorW(nullptr, other)) return Way::none;
  const auto shape = cursor::extract(handle);
  return shape ? shapeWay(*shape) : Way::none;
}

// ---- Lines in the picture ----------------------------------------------------------------------------------------------
// A part of the screen, rows from the top, 0xXXRRGGBB.
struct Picture { POINT origin{}; int width = 0, height = 0; std::vector<uint32_t> pixels; };
// A straight edge near the finger, or several within a few pixels: the two sides of a thin line, or of a divider with a
// width of its own.
struct Shown {
  Way way = Way::none;
  int from = 0, to = 0;    // how far it goes along itself, desktop pixels
  std::vector<int> tries;  // where across it to ask, the likeliest first
  double away = 0;
  bool brief = false;      // short, like the lines between the headings of a list
};
inline int difference(uint32_t a, uint32_t b) {
  const auto part = [&](int shift) { return std::abs(int(a >> shift & 255) - int(b >> shift & 255)); };
  return std::max({part(0), part(8), part(16)});
}
// finger: desktop pixels; scale: the monitor's (1 at 100 %). The nearest first, the brief ones after all others.
inline std::vector<Shown> shownLines(const Picture& picture, POINT finger, int reachX, int reachY, double scale) {
  std::vector<Shown> found;
  if (picture.width < 3 || picture.height < 3 || picture.pixels.size() < size_t(picture.width) * size_t(picture.height)) return found;
  const auto scaled = [scale](double size) { return std::max(1, int(std::lround(size * scale))); };
  for (const bool upright : {true, false}) {
    const int across = upright ? picture.width : picture.height, along = upright ? picture.height : picture.width, reach = upright ? reachX : reachY;
    const int fingerAcross = upright ? finger.x - picture.origin.x : finger.y - picture.origin.y, fingerAlong = upright ? finger.y - picture.origin.y : finger.x - picture.origin.x;
    const LONG originAcross = upright ? picture.origin.x : picture.origin.y, originAlong = upright ? picture.origin.y : picture.origin.x;
    if (reach <= 0 || fingerAcross < 0 || fingerAcross >= across || fingerAlong < 0 || fingerAlong >= along) continue;
    const auto pixel = [&](int a, int n) { return picture.pixels[upright ? size_t(n) * size_t(picture.width) + size_t(a) : size_t(a) * size_t(picture.width) + size_t(n)]; };
    // The edge before pixel a.
    const auto step = [&](int a, int n) { return difference(pixel(a - 1, n), pixel(a, n)); };
    const int beyond = scaled(6), first = std::max(1, fingerAcross - reach - beyond), last = std::min(across - 1, fingerAcross + reach + beyond);
    if (first > last) continue;
    // How restless the picture is anyway: in a photograph everything is an edge, and none of them is a line.
    std::vector<int> restless;
    const int low = std::max(0, fingerAlong - scaled(40)), high = std::min(along - 1, fingerAlong + scaled(40));
    for (int a = first; a <= last; ++a) { int sum = 0; for (int n = low; n <= high; ++n) sum += std::min(step(a, n), 64); restless.push_back(sum * 16 / (high - low + 1)); }
    std::nth_element(restless.begin(), restless.begin() + restless.size() / 2, restless.end());
    const int usual = restless[restless.size() / 2];
    struct Edge { int at, from, to; };
    std::vector<Edge> longer, brief;
    const int gap = scaled(4);
    for (int a = first; a <= last; ++a) {
      int from = std::numeric_limits<int>::max(), to = -1, different = 0; int64_t strength = 0;
      for (const int way : {-1, 1}) {
        int silent = 0;
        for (int n = way < 0 ? fingerAlong : fingerAlong + 1; n >= 0 && n < along; n += way) {
          const int by = step(a, n);
          if (by >= 3) { silent = 0; from = std::min(from, n); to = std::max(to, n); ++different; strength += std::min(by, 64); } else if (++silent > gap) break;
        }
      }
      const int length = to - from + 1;
      if (!different || length < scaled(14) || different * 4 < length * 3 || (usual >= 24 && strength * 16 / different < int64_t(usual) * 3)) continue;
      if (length >= scaled(80)) { longer.push_back({a, from, to}); continue; }
      // Brief: nothing else beside it, or it is a letter.
      int other = 0, looked = 0;
      for (const int beside : {-4, -3, -2, 2, 3, 4}) if (const int b = a + beside; b >= 1 && b < across) for (int n = from; n <= to; ++n) { ++looked; other += step(b, n) >= 3 ? 1 : 0; }
      if (looked && other * 10 <= looked) brief.push_back({a, from, to});
    }
    const int join = scaled(8), widest = scaled(10), thin = scaled(3), apart = scaled(2);
    for (const auto* edges : {&longer, &brief}) for (size_t i = 0; i < edges->size();) {
      size_t end = i;
      while (end + 1 < edges->size() && (*edges)[end + 1].at - (*edges)[end].at <= join && (*edges)[end + 1].at - (*edges)[i].at <= widest) ++end;
      // More than any divider is wide, and no end yet: something else stands right beside it, such as a list's scroll bar. Apart where the
      // space is widest.
      const auto space = [&](size_t n) { return (*edges)[n + 1].at - (*edges)[n].at; };
      if (end + 1 < edges->size() && space(end) <= join) for (size_t n = end; n-- > i;) if (space(n) > space(end)) end = n;
      Shown shown; shown.way = upright ? Way::upright : Way::level; shown.brief = edges == &brief;
      shown.from = std::numeric_limits<int>::max(); shown.to = std::numeric_limits<int>::min();
      for (size_t n = i; n <= end; ++n) { shown.from = std::min(shown.from, int((*edges)[n].from + originAlong)); shown.to = std::max(shown.to, int((*edges)[n].to + originAlong)); }
      const int lowest = (*edges)[i].at, highest = (*edges)[end].at;
      const auto propose = [&](int a) { if (a < 0 || a >= across || shown.tries.size() >= 4) return; const int place = int(a + originAcross); if (std::none_of(shown.tries.begin(), shown.tries.end(), [&](int had) { return std::abs(had - place) < apart; })) shown.tries.push_back(place); };
      // Between the outermost edges: the middle of the divider. One edge alone: on the finger's side of it.
      const bool before = fingerAcross < lowest;
      if (lowest == highest) propose(before ? lowest - 1 : lowest); else propose((lowest + highest - 1) / 2);
      for (size_t n = i; n < end; ++n) if ((*edges)[n + 1].at - (*edges)[n].at <= thin) propose(((*edges)[n].at + (*edges)[n + 1].at - 1) / 2);
      propose(before ? lowest - 1 : highest); propose(before ? highest : lowest - 1);
      i = end + 1;
      if (shown.tries.empty()) continue;
      shown.away = std::abs(double(shown.tries.front() - (upright ? finger.x : finger.y)));
      if (shown.away <= reach) found.push_back(std::move(shown));
    }
  }
  std::stable_sort(found.begin(), found.end(), [](const Shown& a, const Shown& b) { return a.brief != b.brief ? b.brief : a.away < b.away; });
  return found;
}

// ---- Borders of windows ------------------------------------------------------------------------------------------------
// One place of a window's border to ask the window about.
struct BorderTry { Way way; POINT at; LRESULT code; RECT shown; POINT corner; double away; };
// frame: what shows of the window. caption: the finger is on its title bar. The nearest first.
inline std::vector<BorderTry> borderTries(const RECT& frame, POINT finger, int reachX, int reachY, double scale, bool caption) {
  std::vector<BorderTry> tries;
  const auto scaled = [scale](double size) { return std::max(1, int(std::lround(size * scale))); };
  const bool inside = finger.x >= frame.left && finger.x < frame.right && finger.y >= frame.top && finger.y < frame.bottom;
  if (frame.right - frame.left < scaled(60) || frame.bottom - frame.top < scaled(40) || (inside && caption)) return tries;
  // Outside of what shows, then just inside, where another window lies beside it or the program draws its own frame.
  const int outside = scaled(3), inner = scaled(3), turn = scaled(24);
  const LONG right = frame.right - 1, bottom = frame.bottom - 1;
  const double dl = std::abs(double(finger.x - frame.left)), dr = std::abs(double(finger.x - right)), dt = std::abs(double(finger.y - frame.top)), db = std::abs(double(finger.y - bottom));
  const bool beside = finger.y >= frame.top - reachY && finger.y <= bottom + reachY, above = finger.x >= frame.left - reachX && finger.x <= right + reachX;
  // The top edge has the title bar below it, which moves the window: only from outside.
  const bool left_ = beside && dl <= reachX, right_ = beside && dr <= reachX, top_ = above && dt <= reachY && finger.y < frame.top, bottom_ = above && db <= reachY;
  const auto corner = [&](bool rightSide, bool bottomSide, LRESULT code) {
    const POINT at{rightSide ? right : frame.left, bottomSide ? bottom : frame.top};
    for (const int by : {outside, 0, -1, -inner}) tries.push_back({Way::corner, {at.x + (rightSide ? by : -by), at.y + (bottomSide ? by : -by)}, code, {frame.left, frame.top, right, bottom}, at, std::hypot(rightSide ? dr : dl, bottomSide ? db : dt)});
  };
  if (right_ && bottom_) corner(true, true, HTBOTTOMRIGHT); else if (left_ && bottom_) corner(false, true, HTBOTTOMLEFT);
  else if (right_ && top_) corner(true, false, HTTOPRIGHT); else if (left_ && top_) corner(false, false, HTTOPLEFT);
  const auto corners = ptrdiff_t(tries.size());
  const auto side = [&](bool upright, LONG edge, int outward, LRESULT code, double away) {
    const LONG along = upright ? std::clamp(finger.y, frame.top + turn, std::max(frame.top + turn, bottom - turn)) : std::clamp(finger.x, frame.left + turn, std::max(frame.left + turn, right - turn));
    for (const int by : {outside, 0, -1, -inner}) {
      const LONG place = edge + outward * by;
      tries.push_back({upright ? Way::upright : Way::level, upright ? POINT{place, along} : POINT{along, place}, code, upright ? RECT{edge, frame.top, edge, bottom} : RECT{frame.left, edge, right, edge}, {}, away});
    }
  };
  if (left_ && (dl <= dr || !right_)) side(true, frame.left, -1, HTLEFT, dl); else if (right_) side(true, right, 1, HTRIGHT, dr);
  if (top_) side(false, frame.top, -1, HTTOP, dt); else if (bottom_) side(false, bottom, 1, HTBOTTOM, db);
  // The corner first, though a side is always nearer; where it does not answer, the sides that meet there.
  std::stable_sort(tries.begin() + corners, tries.end(), [](const BorderTry& a, const BorderTry& b) { return a.away < b.away; });
  return tries;
}

// ---- The look ----------------------------------------------------------------------------------------------------------
// The window at a place: its own and the one it belongs to.
struct Under { HWND window = nullptr, root = nullptr; bool chromium = false, browser = false; };
struct Asked { uint64_t token = 0; uint32_t id = 0; POINT finger{}; int reachX = 0, reachY = 0; RECT area{}; std::string session; };
struct Counts { uint32_t asked = 0, borders = 0, lines = 0, none = 0, ended = 0, hovers = 0, mostMs = 0; uint64_t allMs = 0; };

// The worker's word at the end of a stream, for the service's journal: hostAction 315. expected = questions, items = borders of
// windows named, width = other lines named, missing = no line there, dropped = the finger went before the answer, height =
// lines taken, fallback = places the mouse asked at, stale = the longest look and format = the usual one (ms).
inline constexpr const char* looksType = "worker.edge.looks";
inline std::string looksWord(const std::string& session, const Counts& counts, uint32_t takes) {
  std::ostringstream out;
  out << "{\"type\":\"" << looksType << "\",\"sessionId\":" << jsonQuote(session) << ",\"expected\":" << counts.asked << ",\"items\":" << counts.borders << ",\"width\":" << counts.lines << ",\"missing\":" << counts.none
      << ",\"dropped\":" << counts.ended << ",\"height\":" << takes << ",\"fallback\":" << counts.hovers << ",\"stale\":" << counts.mostMs << ",\"format\":" << (counts.asked ? counts.allMs / counts.asked : 0) << '}';
  return out.str();
}
inline bool looksNumber(const Json& word, const char* name, int64_t& out) {
  const auto* number = std::get_if<double>(&word.get(name).value);
  if (!number || !(*number >= 0) || *number > 4294967295.0 || std::floor(*number) != *number) return false;
  out = int64_t(*number); return true;
}

// What the look needs of Windows and of the injector (RemoteInput); the tests bring their own.
struct Env {
  std::function<double(POINT)> scale;
  std::function<bool(POINT)> closed;  // nothing is to be looked for now: a menu is open, a game has the mouse
  std::function<std::vector<Line>(const Asked&, double scale)> borders;  // the nearest first
  std::function<bool(const Under&, POINT)> border;  // that place is a border of the window there
  std::function<std::optional<Picture>(const RECT&)> picture;
  std::function<Under(POINT)> under;
  std::function<Way()> cursor;  // what the cursor on the screen says
  std::function<Way()> last;    // the same of one that is put away while a finger is down: it stands there again when the mouse moves
  std::function<bool()> shows;  // some cursor stands on the screen, whatever it says
  // The injector. False: the finger no longer rests there, and nothing was done.
  std::function<bool(uint64_t token)> resting;
  std::function<bool(uint64_t token, const std::vector<POINT>&, bool chromium)> hover;
  std::function<void(uint64_t token)> back;
  std::function<bool(uint64_t token, const Line&)> found;
  std::function<void(const Asked&, const Line&)> answer;
  std::function<void(int ms)> pause = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
};

// A place beside another along a line: never across it.
inline POINT besideAlong(POINT at, Way way, int by, const RECT& area) {
  LONG& moved = way == Way::level ? at.x : at.y;
  const LONG low = way == Way::level ? area.left : area.top, high = (way == Way::level ? area.right : area.bottom) - 1;
  moved = moved + by > high || moved + by < low ? moved - by : moved + by;
  return at;
}
// The time of the mouse's words beside a finger over Chromium (see above): before the finger came down. 0 would mean now.
inline DWORD earlier(DWORD fingerCame) { const DWORD time = fingerCame - 1; return time ? time : time - 1; }
// A page that has not answered after so many ms is told once more, by a pixel along the line and back.
inline constexpr int chromiumAgain = 20;
inline constexpr std::chrono::milliseconds lookLongest{300};
inline constexpr int lookTries = 8;
// How long a program is given for its cursor (ms): at the first place longer, where one that was at rest wakes up first, and
// at the last one longest, when there is nothing else to name. Browsers need more of it than all others (see above).
struct Patience { int first, next, last; };
inline constexpr Patience browserPatience{70, 45, 120}, plainPatience{50, 25, 60};
// A browser's tap is one that went less than 15 pixels (Chromium), 10 (Firefox) or 30 (VS Code's own code) at 100 %; and a finger
// that stood still for 40 ms before it was lifted does not throw the page (Chromium).
inline constexpr int touchAside = 40, touchStill = 45;
// Between the end of a touch over a browser and the button (see above).
inline constexpr int touchEnded = 60;

// One thread, one question at a time; a new one ends the one before it (its finger no longer rests).
class Look {
 public:
  explicit Look(Env env) : env_(std::move(env)) {}
  ~Look() {
    { std::lock_guard lock(mutex_); closing_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
  }
  Look(const Look&) = delete;
  Look& operator=(const Look&) = delete;
  void ask(Asked asked) {
    { std::lock_guard lock(mutex_); if (closing_) return; waiting_ = std::move(asked); if (!thread_.joinable()) thread_ = std::thread([this] { run(); }); }
    wake_.notify_all();
  }
  Counts counts() { std::lock_guard lock(mutex_); return counts_; }
  Counts takeCounts() { std::lock_guard lock(mutex_); return std::exchange(counts_, Counts{}); }

  // The look itself, on the caller's thread (run(), the tests).
  std::optional<Line> look(const Asked& asked) {
    const auto began = std::chrono::steady_clock::now();
    const double scale = std::max(0.5, env_.scale(asked.finger));
    if (!env_.resting(asked.token) || env_.closed(asked.finger)) return {};
    const Under home = env_.under(asked.finger);
    auto borders = env_.borders(asked, scale);
    std::optional<Line> best; if (!borders.empty()) { best = borders.front(); over(home, scale, *best); }
    // A border that near is the one: nothing else could be told from it.
    if (best && best->away <= 4 * scale) return best;
    const int beyondX = asked.reachX + int(std::lround(12 * scale)), beyondY = asked.reachY + int(std::lround(12 * scale)), length = int(std::lround(150 * scale));
    RECT part{asked.finger.x - std::max(beyondX, length), asked.finger.y - std::max(beyondY, length), asked.finger.x + std::max(beyondX, length) + 1, asked.finger.y + std::max(beyondY, length) + 1}, seen{};
    if (!IntersectRect(&seen, &part, &asked.area) || (home.browser && !home.chromium)) return best;
    const auto picture = env_.picture(seen);
    if (!picture || !env_.resting(asked.token)) return best;
    // answered: after a movement of this look a cursor was seen that is no line's, so what a line's cursor says from then on is new.
    bool hovered = false, answered = false;
    const auto late = [&] { return std::chrono::steady_clock::now() - began > lookLongest; };
    // Where to ask, the nearest line first.
    const auto lines = home.root ? shownLines(*picture, asked.finger, asked.reachX, asked.reachY, scale) : std::vector<Shown>{};
    struct Place { const Shown* shown; POINT at; Under under; };
    std::vector<Place> places;
    const auto mayAsk = [&](POINT at, const Under& under) { return PtInRect(&asked.area, at) && under.root == home.root && !env_.border(under, at); };
    for (const auto& shown : lines) for (const int across : shown.tries) {
      if ((best && best->away <= shown.away) || places.size() >= size_t(lookTries) || late()) break;
      const POINT at = shown.way == Way::upright ? POINT{across, asked.finger.y} : POINT{asked.finger.x, across};
      // A window's border shows in the picture too. Its own rules are above: not from the title bar, and the corner first.
      if (const Under under = env_.under(at); mayAsk(at, under)) places.push_back({&shown, at, under});
    }
    // Goes there and waits for what the program makes of it. `until`: what is waited for.
    const auto ask = [&](POINT at, Way way, const Under& under, int patience, const std::function<bool(Way)>& until) {
      if (!env_.hover(asked.token, {at}, under.chromium)) return false;
      hovered = true; { std::lock_guard lock(mutex_); ++counts_.hovers; }
      for (auto from = std::chrono::steady_clock::now(), sent = from;;) {
        const Way now_ = env_.cursor();
        if (now_ == Way::none && env_.shows()) answered = true;
        if (until(now_)) return true;
        const auto now = std::chrono::steady_clock::now();
        if (now - from >= std::chrono::milliseconds(patience) || !env_.resting(asked.token)) return false;
        if (under.chromium && now - sent >= std::chrono::milliseconds(chromiumAgain)) { if (!env_.hover(asked.token, {besideAlong(at, way, 1, asked.area), at}, true)) return false; sent = now; }
        env_.pause(1);
      }
    };
    // Whether a place is at one of the lines: the nearest place asked about at it.
    const auto beside = [&](const Shown& shown, POINT at) { int least = std::numeric_limits<int>::max(); for (const int across : shown.tries) least = std::min(least, std::abs(across - int(shown.way == Way::upright ? at.x : at.y))); return least; };
    const int close = std::max(4, int(std::lround(6 * scale)));
    // The cursor of a line that was dragged a moment ago still stands, and says nothing of the next one: first to a place with
    // no line, the finger's own or one beside it, until another cursor stands there.
    const auto clear = [&] {
      for (const int by : {0, 12, -12, 20, -20, 28, -28}) {
        const LONG away = LONG(std::lround(by * scale)); const POINT free{asked.finger.x + away, asked.finger.y + away}; const Under under = env_.under(free);
        if (!mayAsk(free, under) || std::any_of(lines.begin(), lines.end(), [&](const Shown& shown) { return beside(shown, free) < close; })) continue;
        return ask(free, Way::upright, under, (under.browser ? browserPatience : plainPatience).last, [&](Way) { return under.chromium ? answered : env_.last() == Way::none; });
      }
      return false;
    };
    if (!places.empty() && env_.last() != Way::none && !clear()) places.clear();
    // Chromium sets no cursor that it believes to stand already, and under a finger that one is hidden: at the line dragged last nothing
    // shows at all. Once another place has shown a cursor, the first of those is asked again.
    std::optional<Place> unseen; bool again = false;
    for (size_t n = 0; n < places.size() && !late() && env_.resting(asked.token); ++n) {
      const Place place = places[n]; Way said = Way::none; const Patience& patience = place.under.browser ? browserPatience : plainPatience;
      const auto here = [&](int longest) { return ask(place.at, place.shown->way, place.under, longest, [&](Way now) { said = now; return now != Way::none; }); };
      const bool lastPlace = n + 1 == places.size() && !best;
      if (!here(lastPlace ? patience.last : n ? patience.next : patience.first)) {
        if (!env_.shows()) { if (place.under.chromium && !unseen && !again) unseen = place; }
        else if (unseen) { places.insert(places.begin() + ptrdiff_t(n) + 1, *unseen); unseen.reset(); again = true; }
        continue;
      }
      // Chromium, and this is the first cursor of all: it may be the one from before (see above). Then the same once more. A page that
      // itself has begun to drag the line under the finger says so wherever the mouse goes: that is no other line's cursor.
      if (place.under.chromium && !answered) {
        const bool mine = place.shown->away <= 4 * scale && said == place.shown->way;
        // How fast it answers it has just shown, so the same place gets no more than that: 120 ms more at the edge of a marked row of
        // VS Code's list had left no time for the line behind it.
        const auto asking = std::chrono::steady_clock::now(); const bool other = clear();
        const int took = int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - asking).count());
        if ((!other && !mine) || !env_.resting(asked.token) || !here(lastPlace || !other ? patience.last : std::clamp(30 + 2 * took, patience.next, patience.last))) continue;
      }
      // The program knows better than the picture how the line stands: between two headings of a list the mouse was asked about
      // the lower edge of the heading.
      const Shown* drawn = said == place.shown->way ? place.shown : nullptr;
      if (!drawn) for (const auto& shown : lines) if (shown.way == said && beside(shown, place.at) < close && (!drawn || beside(shown, place.at) < beside(*drawn, place.at))) drawn = &shown;
      const bool upright = said == Way::upright; const int across = upright ? place.at.x : place.at.y, along = upright ? place.at.y : place.at.x, low = upright ? asked.area.top : asked.area.left, high = (upright ? asked.area.bottom : asked.area.right) - 1, half = int(std::lround(12 * scale));
      const int from = drawn ? drawn->from : std::max(low, along - half), to = std::max(from + 1, drawn ? drawn->to : std::min(high, along + half));
      Line line; line.way = said; line.press = place.at; line.chromium = place.under.chromium; line.away = said == place.shown->way ? place.shown->away : 0; over(home, scale, line);
      line.shown = upright ? RECT{across, from, across, to} : RECT{from, across, to, across};
      best = line;
      break;
    }
    // The mouse goes straight back to where it was: a page that is made to see it beside the line keeps it there, and VS Code opens a
    // bubble there half a second later, over the line.
    if (hovered) env_.back(asked.token);
    return best;
  }

 private:
  // The finger is over a browser: how its touch is taken back.
  static void over(const Under& home, double scale, Line& line) { if (home.browser) { line.aside = int(std::lround(touchAside * scale)); line.wait = touchEnded; } }
  void run() {
    for (;;) {
      Asked asked;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return closing_ || waiting_; });
        if (closing_) return;
        asked = std::move(*waiting_); waiting_.reset(); ++counts_.asked;
      }
      const auto from = std::chrono::steady_clock::now();
      std::optional<Line> line;
      try { line = look(asked); } catch (...) { env_.back(asked.token); }
      const bool told = line && env_.found(asked.token, *line), rested = told || env_.resting(asked.token);
      const auto ms = uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count());
      if (told) try { env_.answer(asked, *line); } catch (...) { }
      std::lock_guard lock(mutex_);
      counts_.allMs += ms; counts_.mostMs = std::max(counts_.mostMs, ms);
      if (told) ++(line->border ? counts_.borders : counts_.lines); else ++(rested ? counts_.none : counts_.ended);
    }
  }
  Env env_;
  std::mutex mutex_; std::condition_variable wake_; std::thread thread_; bool closing_ = false;
  std::optional<Asked> waiting_; Counts counts_;
};

// ---- Of Windows --------------------------------------------------------------------------------------------------------
namespace native {
inline double scale(POINT at) { const unsigned dpi = cursor::detail::monitorDpi(at); return double(dpi ? dpi : USER_DEFAULT_SCREEN_DPI) / USER_DEFAULT_SCREEN_DPI; }
inline std::wstring className(HWND window) { wchar_t name[64]{}; return window && GetClassNameW(window, name, int(std::size(name))) > 0 ? std::wstring(name) : std::wstring(); }
inline Under under(POINT at) {
  Under result; result.window = WindowFromPoint(at);
  if (!result.window) return result;
  result.root = GetAncestor(result.window, GA_ROOT); result.chromium = chromiumWindow(result.window);
  result.browser = result.chromium || className(result.window).starts_with(L"Mozilla");
  return result;
}
// Somebody else has the mouse, or it must not move: a menu is open, a window is being moved, something is being dragged, a
// program hides the cursor or keeps it in a place (a game). Chromium takes the cursor away while a finger is down (there is
// no handle then), and a PC without a mouse shows none.
inline bool closed(POINT finger) {
  CURSORINFO cursor{sizeof(CURSORINFO)};
  if (!GetCursorInfo(&cursor) || (cursor.flags == 0 && cursor.hCursor && GetSystemMetrics(SM_MOUSEPRESENT))) return true;
  RECT kept{}; const RECT desktop = remotePointerDesktopBounds();
  if (GetClipCursor(&kept) && (kept.left > desktop.left || kept.top > desktop.top || kept.right < desktop.right || kept.bottom < desktop.bottom)) return true;
  GUITHREADINFO info{sizeof(GUITHREADINFO)};
  if (GetGUIThreadInfo(0, &info) && ((info.flags & (GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE | GUI_INMOVESIZE)) || info.hwndCapture)) return true;
  const HWND window = WindowFromPoint(finger);
  return !window || className(GetAncestor(window, GA_ROOT)) == L"#32768";
}
inline bool frameOf(HWND window, RECT& frame, bool& cloaked) {
  using Get = HRESULT(WINAPI*)(HWND, DWORD, void*, DWORD);  // dwmapi is not linked by every target that includes this header
  static const Get get = [] { const HMODULE module = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); return module ? reinterpret_cast<Get>(GetProcAddress(module, "DwmGetWindowAttribute")) : nullptr; }();
  DWORD hidden = 0;
  if (!get || FAILED(get(window, 9 /* DWMWA_EXTENDED_FRAME_BOUNDS */, &frame, sizeof(frame)))) return false;
  cloaked = SUCCEEDED(get(window, 14 /* DWMWA_CLOAKED */, &hidden, sizeof(hidden))) && hidden;
  return true;
}
inline LRESULT hitTest(HWND window, POINT at, int longest = 40) {
  DWORD_PTR code = HTNOWHERE;
  return longest > 0 && SendMessageTimeoutW(window, WM_NCHITTEST, 0, MAKELPARAM(at.x, at.y), SMTO_ABORTIFHUNG | SMTO_BLOCK, UINT(longest), &code) ? LRESULT(code) : HTNOWHERE;
}
inline bool border(const Under& under, POINT at) { const LRESULT code = hitTest(under.root, at); return code >= HTLEFT && code <= HTBOTTOMRIGHT; }
// A program that is busy answers late (Explorer after its window was given another size): all questions together get that long.
inline constexpr int hitTestsLongest = 200;
inline std::vector<Line> borders(const Asked& asked, double scale) {
  std::vector<Line> found;
  const ULONGLONG began = GetTickCount64();
  const auto code = [began](HWND window, POINT at) { return hitTest(window, at, hitTestsLongest - int(GetTickCount64() - began)); };
  const HWND home = GetAncestor(WindowFromPoint(asked.finger), GA_ROOT);
  int looked = 0;
  for (HWND window = GetTopWindow(nullptr); window && looked < 1024; window = GetWindow(window, GW_HWNDNEXT), ++looked) {
    if (!IsWindowVisible(window) || IsIconic(window) || IsZoomed(window) || !(GetWindowLongW(window, GWL_STYLE) & WS_THICKFRAME)) continue;
    RECT outer{};
    const int around = int(std::lround(16 * scale));
    if (!GetWindowRect(window, &outer) || asked.finger.x < outer.left - asked.reachX - around || asked.finger.x > outer.right + asked.reachX + around ||
        asked.finger.y < outer.top - asked.reachY - around || asked.finger.y > outer.bottom + asked.reachY + around) continue;
    RECT frame{}; bool cloaked = false;
    if (!frameOf(window, frame, cloaked) || cloaked) continue;
    bool caption = false;
    if (window == home) { const LRESULT own = code(window, asked.finger); caption = own == HTCAPTION || own == HTSYSMENU || own == HTMINBUTTON || own == HTMAXBUTTON || own == HTCLOSE; }
    for (const auto& next : borderTries(frame, asked.finger, asked.reachX, asked.reachY, scale, caption)) {
      if (!PtInRect(&asked.area, next.at)) continue;
      const HWND there = WindowFromPoint(next.at);
      if (!there || GetAncestor(there, GA_ROOT) != window || code(window, next.at) != next.code) continue;
      Line line; line.way = next.way; line.press = next.at; line.corner = next.corner; line.border = true; line.away = next.away;
      line.shown = {std::clamp(next.shown.left, asked.area.left, asked.area.right - 1), std::clamp(next.shown.top, asked.area.top, asked.area.bottom - 1), std::clamp(next.shown.right, asked.area.left, asked.area.right - 1), std::clamp(next.shown.bottom, asked.area.top, asked.area.bottom - 1)};
      found.push_back(line);
      break;
    }
  }
  std::stable_sort(found.begin(), found.end(), [](const Line& a, const Line& b) { return a.away < b.away; });
  return found;
}
inline std::optional<Picture> picture(const RECT& part) {
  Picture result; result.origin = {part.left, part.top}; result.width = part.right - part.left; result.height = part.bottom - part.top;
  if (result.width <= 0 || result.height <= 0 || result.width > 4096 || result.height > 4096) return {};
  const HDC screen = GetDC(nullptr); if (!screen) return {};
  const HDC memory = CreateCompatibleDC(screen);
  BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = result.width; info.bmiHeader.biHeight = -result.height; info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr; const HBITMAP bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
  bool copied = false;
  if (bitmap && bits) {
    const HGDIOBJ before = SelectObject(memory, bitmap);
    copied = BitBlt(memory, 0, 0, result.width, result.height, screen, part.left, part.top, SRCCOPY) != FALSE;
    GdiFlush();
    if (copied) { const auto* from = static_cast<const uint32_t*>(bits); result.pixels.assign(from, from + size_t(result.width) * size_t(result.height)); }
    SelectObject(memory, before);
  }
  if (bitmap) DeleteObject(bitmap);
  if (memory) DeleteDC(memory);
  ReleaseDC(nullptr, screen);
  return copied ? std::optional{std::move(result)} : std::nullopt;
}
// While a finger is down Windows shows none; the mouse brings it back.
inline Way cursorOf(bool shownOnly) {
  CURSORINFO info{sizeof(CURSORINFO)};
  if (!GetCursorInfo(&info) || !info.hCursor || (shownOnly && !(info.flags & CURSOR_SHOWING) && (info.flags || GetSystemMetrics(SM_MOUSEPRESENT)))) return Way::none;
  // The last one is kept: a wait asks for it every millisecond.
  thread_local HCURSOR last = nullptr; thread_local Way way = Way::none; thread_local ULONGLONG at = 0;
  if (const ULONGLONG now = GetTickCount64(); info.hCursor != last || now - at > 1000) { last = info.hCursor; way = cursorWay(last); at = now; }
  return way;
}
inline bool shows() { CURSORINFO info{sizeof(CURSORINFO)}; return GetCursorInfo(&info) && info.hCursor && ((info.flags & CURSOR_SHOWING) || (!info.flags && !GetSystemMetrics(SM_MOUSEPRESENT))); }
inline void rest(int ms) {
  thread_local const struct Timer { HANDLE value = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS); ~Timer() { if (value) CloseHandle(value); } } timer;
  LARGE_INTEGER due{}; due.QuadPart = -10000LL * ms;
  if (!timer.value || !SetWaitableTimer(timer.value, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer.value, 100) != WAIT_OBJECT_0) Sleep(DWORD(ms));
}
// Env's half of Windows.
inline Env env() { Env env; env.scale = scale; env.closed = closed; env.borders = borders; env.border = border; env.picture = picture; env.under = under; env.cursor = [] { return cursorOf(true); }; env.last = [] { return cursorOf(false); }; env.shows = shows; env.pause = rest; return env; }
}  // namespace native

// ---- The drag ----------------------------------------------------------------------------------------------------------
// Where the mouse goes as the finger moves: with it, across the line only.
inline POINT dragged(const Line& line, POINT rest, POINT finger, const RECT& area) {
  POINT at = line.press;
  if (line.way != Way::level) at.x = std::clamp(at.x + finger.x - rest.x, area.left, area.right - 1);
  if (line.way != Way::upright) at.y = std::clamp(at.y + finger.y - rest.y, area.top, area.bottom - 1);
  return at;
}
// Where the touch goes aside (Line::aside): across the page, which is seldom wider than its window. On the line itself along it
// instead: a page that follows touches by itself would take its line with the finger. The second place is a pixel farther:
// Chromium sees that a finger stands still only when it moves again.
inline std::array<POINT, 2> aside(const Line& line, POINT finger, const RECT& area) {
  const bool along = line.way == Way::upright && !line.border && std::abs(finger.x - line.press.x) * 4 <= line.aside;
  const LONG from = along ? finger.y : finger.x, low = along ? area.top : area.left, high = (along ? area.bottom : area.right) - 1;
  const LONG place = from + line.aside < high ? from + line.aside : std::max(low, from - line.aside);
  std::array<POINT, 2> to{finger, finger};
  (along ? to[0].y : to[0].x) = place;
  (along ? to[1].y : to[1].x) = place > low ? place - 1 : place + 1;
  return to;
}
struct Drag {
  uint32_t id = 0; Line line; POINT rest{}, mouse{};
  // Over a browser: until then Chromium takes the mouse for the finger's, unless its words carry this time (earlier).
  std::chrono::steady_clock::time_point listens{}; DWORD early = 0;
  DWORD time() const { return std::chrono::steady_clock::now() < listens ? early : 0; }
};
// A movement to a desktop pixel (as planRemotePointerInput makes them), or a button where the mouse is. time 0: now.
inline INPUT mouseTo(POINT at, const RECT& desktop, DWORD time = 0) {
  const auto share = [](int64_t pixel, int64_t size) { return LONG((pixel * 65536 + 32768) / std::max<int64_t>(1, size)); };
  INPUT input{}; input.type = INPUT_MOUSE; input.mi.dx = share(int64_t(at.x) - desktop.left, int64_t(desktop.right) - desktop.left); input.mi.dy = share(int64_t(at.y) - desktop.top, int64_t(desktop.bottom) - desktop.top);
  input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK; input.mi.time = time;
  return input;
}
inline INPUT leftButton(bool down, DWORD time = 0) { INPUT input{}; input.type = INPUT_MOUSE; input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; input.mi.time = time; return input; }
}  // namespace host::edge
