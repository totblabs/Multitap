// edge-grab-v1 on the host: the client's two words and the Host's answer, which cursors are for dragging a line, which lines a
// picture shows near a finger, which places of a window's border are asked about, the order and the end of a look, and on the
// actual worker Agent path the taking: the finger's touch is taken back and goes on as the left mouse button, in Chromium's
// way while Chromium takes the mouse for the finger's.
// Everything of Windows but the cursors' pictures is substituted: no OS input is emitted and no window is opened.
#include "agent.hpp"
#include <iostream>
using namespace host;
namespace {
unsigned checks = 0;
void require(bool condition, const std::string& reason) { ++checks; if (!condition) throw std::runtime_error(reason); }
Json parsed(const std::string& text) { return JsonParser::parse(text); }
const std::string session = "00000000-0000-4000-8000-000000000091";
const RECT screen{0, 0, 1921, 1081};  // a share of 1/1920 is a pixel

// ---- Words ----
void words() {
  using namespace edge;
  const std::string start = R"({"type":"session.start","mode":"stream","touchInputProtocol":"touch-input-v1","edgeGrabProtocol":"edge-grab-v1")";
  require(edgeGrabSessionRequested(parsed(start + "}")), "a granted stream");
  require(!edgeGrabSessionRequested(parsed(start + R"(,"mediaProtocol":"tracks-v1"})")), "not independent outputs");
  for (const char* without : {R"({"type":"session.start","mode":"stream","touchInputProtocol":"touch-input-v1"})", R"({"type":"session.start","mode":"stream","edgeGrabProtocol":"edge-grab-v1"})",
                              R"({"type":"session.start","mode":"stream","touchInputProtocol":"touch-input-v1","edgeGrabProtocol":"edge-grab-v2"})"})
    require(!edgeGrabSessionRequested(parsed(without)), without);
  const auto asked = question(parsed(R"({"type":"input","event":"edge","id":7,"x":0.5,"y":0.25,"w":0.01,"h":0.02,"sessionId":"s"})"));
  require(asked && asked->id == 7 && asked->x == 0.5 && asked->y == 0.25 && asked->w == 0.01 && asked->h == 0.02, "a question");
  for (const char* bad : {R"({"type":"input","event":"edge","id":7,"x":0.5,"y":0.25,"w":0.01})", R"({"type":"input","event":"edge","id":7,"x":0.5,"y":0.25,"w":0,"h":0.02})",
                          R"({"type":"input","event":"edge","id":-1,"x":0.5,"y":0.25,"w":0.01,"h":0.02})", R"({"type":"input","event":"edge","id":7,"x":1.5,"y":0.25,"w":0.01,"h":0.02})",
                          R"({"type":"input","event":"edge","id":7,"x":0.5,"y":0.25,"w":0.01,"h":0.02,"more":1})", R"({"type":"inputs","event":"edge","id":7,"x":0.5,"y":0.25,"w":0.01,"h":0.02})"})
    require(!question(parsed(bad)), bad);
  require(taken(parsed(R"({"type":"input","event":"edgeTake","id":7})")) == 7u && !taken(parsed(R"({"type":"input","event":"edgeTake"})")) && !taken(parsed(R"({"type":"input","event":"edgeTake","id":7,"x":1})")) && !taken(parsed(R"({"type":"input","event":"edgeTake","id":7.5})")), "a taking");

  Line line; line.way = Way::upright; line.press = {963, 540}; line.shown = {960, 108, 960, 972};
  auto said = parsed(answer(session, 7, line, screen));
  require(said.get("type").string() == "edge.line" && said.get("sessionId").string() == session && said.get("id").number() == 7 && said.get("x").number() == 0.5 && said.get("y").number() == 0.5 && said.get("left").number() == 0.5 &&
          said.get("right").number() == 0.5 && said.get("top").number() == 0.1 && said.get("bottom").number() == 0.9, "an upright line is told where it shows, not where the mouse takes it");
  line.way = Way::level; line.press = {100, 543}; line.shown = {192, 540, 1728, 540};
  said = parsed(answer(session, 7, line, screen));
  require(said.get("x").number() == 0.1 && said.get("y").number() == 0.5 && said.get("left").number() == 0.1 && said.get("right").number() == 0.9 && said.get("top").number() == 0.5 && said.get("bottom").number() == 0.5, "a level one, its place on the line");
  line.way = Way::corner; line.corner = {1728, 972}; line.shown = {192, 108, 1728, 972};
  said = parsed(answer(session, 7, line, screen));
  require(said.get("x").number() == 0.9 && said.get("y").number() == 0.9 && said.get("left").number() == 0.1 && said.get("top").number() == 0.1, "a corner, and the two edges that meet there");

  Counts counts; counts.asked = 4; counts.borders = 1; counts.lines = 2; counts.ended = 1; counts.hovers = 9; counts.mostMs = 80; counts.allMs = 200;
  const auto word = parsed(looksWord(session, counts, 2)); int64_t n = -1;
  require(word.get("type").string() == looksType && looksNumber(word, "expected", n) && n == 4 && looksNumber(word, "format", n) && n == 50 && looksNumber(word, "height", n) && n == 2, "the worker's word for the journal");
  require(!looksNumber(word, "type", n) && !looksNumber(parsed(R"({"a":-1})"), "a", n) && !looksNumber(parsed(R"({"a":1.5})"), "a", n), "numbers only");
}

// ---- Cursors ----
edge::Way drawn(std::vector<std::string> rows, int times = 1) {
  const int height = int(rows.size()) * times; int width = 0; for (const auto& row : rows) width = std::max(width, int(row.size()) * times);
  return edge::cursorPictureWay(width, height, [&](int x, int y) { const auto& row = rows[size_t(y / times)]; return size_t(x / times) < row.size() && row[size_t(x / times)] != '.'; });
}
std::vector<std::string> turned(const std::vector<std::string>& rows) {
  size_t width = 0; for (const auto& row : rows) width = std::max(width, row.size());
  std::vector<std::string> out(width, std::string(rows.size(), '.'));
  for (size_t y = 0; y < rows.size(); ++y) for (size_t x = 0; x < rows[y].size(); ++x) out[x][y] = rows[y][x];
  return out;
}
void cursors() {
  using edge::Way;
  // Shapes of the kinds programs use, drawn here: two arrow heads and a shaft; with a bar; with two lines and a gap on either side
  // of them, as browsers have it.
  const std::vector<std::string> plain{"....#...........#", "...##...........##", "..###...........###", ".#################.#"};
  const std::vector<std::string> arrows{"....#.........#....", "...##.........##...", "..###.........###..", ".#################.", "###################", ".#################.", "..###.........###..", "...##.........##...", "....#.........#...."};
  const std::vector<std::string> bar{".........#.........", ".........#.........", "....#....#....#....", "...##....#....##...", "..###....#....###..", ".#################.", "###################", ".#################.", "..###....#....###..", "...##....#....##...", "....#....#....#....", ".........#.........", ".........#........."};
  const std::vector<std::string> split{".........#.#.........", ".........#.#.........", "...#.....#.#.....#...", "..##.....#.#.....##..", ".##......#.#......##.", "#######..#.#..#######", ".##......#.#......##.", "..##.....#.#.....##..", "...#.....#.#.....#...", ".........#.#.........", ".........#.#........."};
  for (const auto* shape : {&arrows, &bar, &split}) for (int times = 1; times <= 3; ++times) {
    require(drawn(*shape, times) == Way::upright, "an arrow to both sides: " + (*shape)[0] + " x" + std::to_string(times));
    require(drawn(turned(*shape), times) == Way::level, "an arrow up and down: " + (*shape)[0] + " x" + std::to_string(times));
  }
  const std::vector<std::string> cross{"#.........#", ".#.......#.", "..#.....#..", "...#...#...", "....#.#....", ".....#.....", "....#.#....", "...#...#...", "..#.....#..", ".#.......#.", "#.........#"};
  const std::vector<std::string> pan{"......#......", ".....###.....", "....#####....", "...#######...", "..#########..", ".............", "......##.....", ".....####....", "......##.....", ".............", "..#########..", "...#######...", "....#####....", ".....###.....", "......#......"};
  const std::vector<std::string> four{"......#......", ".....###.....", "....#####....", "......#......", "..#...#...#..", ".##...#...##.", "#############", ".##...#...##.", "..#...#...#..", "......#......", "....#####....", ".....###.....", "......#......"};
  const std::vector<std::string> beam{"###.###", "...#...", "...#...", "...#...", "...#...", "...#...", "...#...", "...#...", "...#...", "...#...", "...#...", "###.###"};
  const std::vector<std::string> square{"###########", "#.........#", "#.........#", "#.........#", "#.........#", "#.........#", "#.........#", "#.........#", "###########"};
  for (const auto* shape : {&plain, &cross, &pan, &four, &beam, &square}) for (int times = 1; times <= 3; ++times) require(drawn(*shape, times) == Way::none && drawn(turned(*shape), times) == Way::none, "no line is dragged with it: " + (*shape)[1]);
  require(drawn({""}) == Way::none && drawn({"#"}) == Way::none, "nothing, and a dot");
  // Windows' own, as this machine has them: by their handle, and the same out of their pictures.
  const std::pair<LPCWSTR, Way> own[]{{IDC_SIZEWE, Way::upright}, {IDC_SIZENS, Way::level}, {IDC_ARROW, Way::none}, {IDC_IBEAM, Way::none}, {IDC_HAND, Way::none}, {IDC_WAIT, Way::none}, {IDC_CROSS, Way::none},
                                      {IDC_SIZEALL, Way::none}, {IDC_SIZENWSE, Way::none}, {IDC_SIZENESW, Way::none}, {IDC_NO, Way::none}, {IDC_UPARROW, Way::none}, {IDC_HELP, Way::none}};
  for (const auto& [id, way] : own) {
    const HCURSOR handle = LoadCursorW(nullptr, id);
    require(handle && edge::cursorWay(handle) == way, "Windows' cursor " + std::to_string(size_t(id)));
    const auto shape = cursor::extract(handle);
    if (shape) require(edge::shapeWay(*shape) == way, "the picture of Windows' cursor " + std::to_string(size_t(id)));
  }
  require(edge::cursorWay(nullptr) == Way::none, "no cursor");
}

// ---- Pictures ----
struct Canvas {
  edge::Picture picture;
  Canvas(POINT origin, int width, int height, uint32_t colour) { picture.origin = origin; picture.width = width; picture.height = height; picture.pixels.assign(size_t(width) * size_t(height), colour); }
  void fill(int left, int top, int right, int bottom, uint32_t colour) { for (int y = std::max(top, int(picture.origin.y)); y < std::min<int>(bottom, picture.origin.y + picture.height); ++y) for (int x = std::max(left, int(picture.origin.x)); x < std::min<int>(right, picture.origin.x + picture.width); ++x) picture.pixels[size_t(y - picture.origin.y) * size_t(picture.width) + size_t(x - picture.origin.x)] = colour; }
  void text(int left, int top, int right, int bottom) { for (int y = top; y < bottom; y += 18) for (int x = left; x + 6 < right; x += 7) { fill(x, y, x + 1, y + 9, 0x202020); fill(x + 1, y + (x / 7 % 3) * 4, x + 5, y + (x / 7 % 3) * 4 + 1, 0x404040); if (x / 7 % 2) fill(x + 4, y, x + 5, y + 9, 0x303030); } }
};
// VS Code's side bar at 125 %, pixel for pixel: its list's scroll bar (423 to 432) stands right beside the line, which can be dragged from 435 to 439.
void besideScrollBar(Canvas& canvas) { canvas.fill(0, 0, 4000, 4000, 0x191a1b); canvas.fill(423, 0, 433, 4000, 0x646465); canvas.fill(434, 0, 435, 4000, 0x242526); canvas.fill(440, 0, 441, 4000, 0x242526); canvas.fill(441, 0, 4000, 4000, 0x121314); }
bool shows(const std::vector<edge::Shown>& lines, edge::Way way, int from, int to, size_t within = 2) {
  size_t asked = 0;
  for (const auto& line : lines) for (const int at : line.tries) { if (line.way == way && at >= from && at <= to) return asked < within; ++asked; }
  return false;
}
void pictures() {
  using edge::Way;
  const POINT origin{1000, 500};
  // Two panes with a one-pixel line between them, letters on both sides.
  for (const double scale : {1.0, 1.5, 2.0}) for (const int beside : {-10, -4, 0, 5, 11}) {
    Canvas canvas(origin, 400, 400, 0xffffff); canvas.text(1000, 510, 1190, 900); canvas.fill(1200, 500, 1201, 900, 0xe5e5e5); canvas.fill(1201, 500, 1400, 900, 0xfafafa); canvas.text(1210, 510, 1400, 900);
    const int by = int(beside * scale); const auto lines = edge::shownLines(canvas.picture, {1200 + by, 700}, int(12 * scale), int(8 * scale), scale);
    require(shows(lines, Way::upright, 1198, 1201) && lines[0].from <= 560 && lines[0].to >= 840, "a thin line between two panes, " + std::to_string(by) + " beside it at " + std::to_string(scale));
  }
  // No line, two colours that differ by three steps, as in dark programs; and a level one.
  {
    Canvas canvas(origin, 400, 400, 0x1f1f1f); canvas.fill(1000, 500, 1200, 900, 0x181818); const auto lines = edge::shownLines(canvas.picture, {1206, 700}, 12, 8, 1);
    require(lines.size() == 1 && shows(lines, Way::upright, 1198, 1201, 1), "two colours that meet");
    // From the finger's side: the place before it is in the pane the finger is in.
    require(lines[0].tries.front() == 1200 && edge::shownLines(canvas.picture, {1190, 700}, 12, 8, 1)[0].tries.front() == 1199, "first on the finger's side");
    Canvas level(origin, 400, 400, 0x1f1f1f); level.fill(1000, 700, 1400, 900, 0x181818); const auto lying = edge::shownLines(level.picture, {1200, 706}, 12, 8, 1);
    require(lying.size() == 1 && shows(lying, Way::level, 698, 701, 1) && lying[0].from == 1000 && lying[0].to == 1399, "a level one");
    require(edge::shownLines(level.picture, {1200, 720}, 12, 8, 1).empty() && edge::shownLines(canvas.picture, {1220, 700}, 12, 8, 1).empty(), "too far from the finger");
  }
  // A divider with a width of its own between two sunken panes (WinForms): the middle of it first.
  {
    Canvas canvas(origin, 400, 400, 0xffffff); canvas.fill(1196, 500, 1205, 900, 0xf0f0f0); canvas.fill(1196, 500, 1197, 900, 0xa0a0a0); canvas.fill(1204, 500, 1205, 900, 0xa0a0a0);
    const auto lines = edge::shownLines(canvas.picture, {1190, 700}, 14, 8, 1);
    require(!lines.empty() && shows(lines, Way::upright, 1199, 1201, 1), "a divider of some width, its middle first");
  }
  // A scroll bar beside the divider is not part of it.
  {
    Canvas canvas(origin, 400, 400, 0xffffff); canvas.fill(1180, 500, 1197, 900, 0xf0f0f0); canvas.fill(1200, 500, 1201, 900, 0xd0d0d0);
    const auto lines = edge::shownLines(canvas.picture, {1204, 700}, 30, 8, 1);
    require(shows(lines, Way::upright, 1199, 1201, 3), "beside a scroll bar");
  }
  // Nor where every edge is near the next one.
  for (const int finger : {451, 428}) {
    Canvas canvas({250, 500}, 400, 400, 0); besideScrollBar(canvas); const auto lines = edge::shownLines(canvas.picture, {finger, 700}, 30, 20, 1.25);
    require(shows(lines, Way::upright, 435, 439, finger == 451 ? 1 : 2), "right beside a scroll bar, from " + std::to_string(finger));
  }
  // The short line between two headings of a list, with their names beside it.
  {
    Canvas canvas(origin, 400, 400, 0xffffff); canvas.fill(1200, 690, 1201, 712, 0xe5e5e5); canvas.fill(1150, 696, 1151, 705, 0); canvas.fill(1210, 696, 1211, 705, 0);
    const auto lines = edge::shownLines(canvas.picture, {1206, 700}, 12, 8, 1);
    require(shows(lines, Way::upright, 1199, 1201, 1) && lines[0].brief, "a brief line");
  }
  // Letters, a photograph and a plain surface are no lines.
  {
    Canvas letters(origin, 400, 400, 0xffffff); letters.text(1000, 500, 1400, 900);
    for (int x = 1180; x < 1220; x += 3) require(edge::shownLines(letters.picture, {x, 703}, 12, 1, 1).empty(), "letters");
    Canvas photograph(origin, 400, 400, 0); uint32_t seed = 7; for (auto& pixel : photograph.picture.pixels) { seed = seed * 1103515245u + 12345u; pixel = (seed >> 8) & 0xffffff; }
    require(edge::shownLines(photograph.picture, {1200, 700}, 12, 8, 1).empty(), "a photograph");
    require(edge::shownLines(Canvas(origin, 400, 400, 0x123456).picture, {1200, 700}, 12, 8, 1).empty(), "nothing at all");
    // ... but a pane beside a photograph is one.
    photograph.fill(1200, 500, 1400, 900, 0x202020); photograph.fill(1199, 500, 1200, 900, 0xffffff);
    require(shows(edge::shownLines(photograph.picture, {1206, 700}, 12, 8, 1), Way::upright, 1198, 1201), "the edge of a photograph");
  }
  // Two lines: the nearer first. At the rim of the picture nothing is read that is not there.
  {
    Canvas canvas(origin, 400, 400, 0xffffff); canvas.fill(1200, 500, 1201, 900, 0x808080); canvas.fill(1220, 500, 1221, 900, 0x808080);
    require(edge::shownLines(canvas.picture, {1213, 700}, 15, 8, 1)[0].tries.front() == 1220 && edge::shownLines(canvas.picture, {1207, 700}, 15, 8, 1)[0].tries.front() == 1200, "the nearer one first");
    for (const POINT at : {POINT{1000, 500}, POINT{1399, 899}, POINT{1000, 899}, POINT{999, 500}, POINT{1400, 900}}) (void)edge::shownLines(canvas.picture, at, 30, 30, 1);
    require(edge::shownLines(edge::Picture{}, {1200, 700}, 12, 8, 1).empty(), "no picture"); ++checks;
  }
}

// ---- Borders ----
void borders() {
  using edge::Way;
  const RECT frame{100, 100, 901, 701};  // shows 100..900 and 100..700
  const auto tries = [&](POINT finger, bool caption = false) { return edge::borderTries(frame, finger, 12, 8, 1, caption); };
  auto got = tries({892, 400});
  require(!got.empty() && got[0].way == Way::upright && got[0].code == HTRIGHT && got[0].at.x == 903 && got[0].at.y == 400 && got[0].shown.left == 900 && got[0].shown.right == 900 && got[0].shown.top == 100 && got[0].shown.bottom == 700 && got[0].away == 8, "from inside the right border");
  require(got.size() == 4 && got[1].at.x == 900 && got[2].at.x == 899 && got[3].at.x == 897, "then at its last pixel, then inside of it");
  got = tries({93, 400}); require(!got.empty() && got[0].code == HTLEFT && got[0].at.x == 97 && got[0].shown.left == 100, "from outside the left one");
  got = tries({500, 706}); require(!got.empty() && got[0].way == Way::level && got[0].code == HTBOTTOM && got[0].at.y == 703 && got[0].shown.top == 700 && got[0].shown.left == 100 && got[0].shown.right == 900, "the bottom one");
  require(tries({500, 104}).empty() && tries({500, 94})[0].code == HTTOP && tries({500, 94})[0].at.y == 97, "the top one only from outside: below it is the title bar");
  require(tries({893, 110}, true).empty() && !tries({893, 110}, false).empty(), "a finger on the title bar moves the window");
  got = tries({905, 704}); require(!got.empty() && got[0].way == Way::corner && got[0].code == HTBOTTOMRIGHT && got[0].at.x == 903 && got[0].at.y == 703 && got[0].corner.x == 900 && got[0].corner.y == 700 && got[0].shown.left == 100 && got[0].shown.top == 100, "the corner");
  require(got.size() == 12 && got[3].way == Way::corner && got[3].at.x == 897 && got[3].at.y == 697 && got[4].way == Way::level && got[4].code == HTBOTTOM && got[4].at.x == 876 && got[4].at.y == 703 && got[4].away == 4 && got[8].way == Way::upright && got[8].code == HTRIGHT && got[8].at.y == 676 && got[8].away == 5, "behind a corner that does not answer the sides, the nearer one first");
  got = tries({96, 704}); require(!got.empty() && got[0].code == HTBOTTOMLEFT && got[0].at.x == 97 && got[1].at.x == 100 && got[1].at.y == 700, "the other one");
  // Near a corner but not at it the border itself is asked about away from the corner's own part.
  got = tries({905, 685}); require(!got.empty() && got[0].code == HTRIGHT && got[0].at.y == 676, "beside a corner");
  require(tries({500, 400}).empty() && tries({920, 400}).empty() && tries({905, 720}).empty(), "nowhere near");
  require(edge::borderTries(RECT{100, 100, 130, 130}, {128, 110}, 12, 8, 1, false).empty(), "a window too small to have borders");
}

// ---- The look ----
struct Desk {
  // A divider: where the program shows its cursor, and after how many of its looks at the mouse.
  int from = 1199, to = 1201, after = 1; edge::Way way = edge::Way::upright; bool chromium = false, browser = false;
  // The cursor of the divider also stands where only another line was asked about (only: there alone); it never changes; so many calls are not heard.
  bool across = false, stuck = false; int only = 0, deaf = 0;
  // Chromium: the cursor is put away until the mouse moves.
  bool away = false;
  // ... and it sets none that it believes to stand already: there nothing shows at all.
  bool quiet = false, showing = false; edge::Way believed = edge::Way::none; double scale = 1;
  // The cursor from before comes back a moment after the mouse moved: until then none stands there.
  bool slips = false;
  edge::Way shown = edge::Way::none, former = edge::Way::none; POINT mouse{50, 50}; int waited = 0;
  bool resting = true, closed = false; int endsAfter = -1, backs = 0; std::vector<std::vector<POINT>> hovers; std::vector<bool> early; std::vector<edge::Line> windows; Canvas canvas{{1000, 500}, 400, 400, 0xffffff}; int pictures = 0; int otherWindowFrom = 1 << 30, borderAt = -1;
  edge::Env env() {
    edge::Env env;
    env.scale = [this](POINT) { return scale; }; env.closed = [this](POINT) { return closed; }; env.borders = [this](const edge::Asked&, double) { return windows; }; env.border = [this](const edge::Under&, POINT at) { return at.x == borderAt; };
    env.picture = [this](const RECT&) { ++pictures; return std::optional{canvas.picture}; };
    env.under = [this](POINT at) { edge::Under under; under.window = under.root = at.x >= otherWindowFrom ? HWND(2) : HWND(1); under.chromium = chromium; under.browser = browser; return under; };
    env.cursor = [this]() -> std::optional<edge::Way> { if (std::exchange(slips, false)) return {}; look(); if (hovers.empty() || (quiet && !showing)) return {}; return shown; }; env.last = [this] { look(); return away && hovers.empty() ? edge::Way::none : shown; };
    env.resting = [this](uint64_t token) { return resting && token == 5; };
    env.hover = [this](uint64_t token, const std::vector<POINT>& moves, bool before) { if (!resting || token != 5) return false; hovers.push_back(moves); early.push_back(before); mouse = moves.back(); waited = 0; if (endsAfter >= 0 && int(hovers.size()) > endsAfter) resting = false; return true; };
    env.back = [this](uint64_t) { ++backs; };
    env.found = [](uint64_t, const edge::Line&) { return true; }; env.answer = [](const edge::Asked&, const edge::Line&) {};
    env.pause = [](int) {};
    return env;
  }
  void look() {
    if (hovers.empty() || stuck) { shown = former; return; }
    if (int(hovers.size()) <= deaf) return;
    if (across && only && std::abs(mouse.y - only) > 1) { shown = edge::Way::none; return; }
    if (++waited < after) return;
    const int at = way == edge::Way::upright ? mouse.x : mouse.y; const edge::Way next = at >= from && at <= to ? way : edge::Way::none;
    if (quiet) { if (next == believed) return; believed = next; showing = true; }
    shown = next;
  }
};
edge::Asked ask(POINT finger) { return {5, 3, finger, 12, 8, RECT{0, 0, 1920, 1080}, session}; }
void looks() {
  using edge::Way;
  const auto thin = [](Desk& desk) { desk.canvas.fill(1200, 500, 1201, 900, 0xcccccc); };
  { Desk desk; thin(desk); edge::Look look(desk.env()); const auto line = look.look(ask({1207, 700}));
    require(line && line->way == Way::upright && !line->border && line->press.x == 1200 && line->press.y == 700 && line->shown.left == 1200 && line->shown.right == 1200 && line->shown.top == 500 && line->shown.bottom == 899 && line->away == 7, "a divider is found");
    require(desk.hovers.size() == 1 && desk.hovers[0].size() == 1 && desk.hovers[0][0].x == 1200 && desk.hovers[0][0].y == 700, "one movement for it");
    require(desk.backs == 1 && !desk.early[0], "and the mouse goes back"); }
  { Desk desk; thin(desk); desk.chromium = true; desk.after = 2; edge::Look look(desk.env()); const auto line = look.look(ask({1207, 700}));
    require(line && line->chromium && desk.hovers.size() == 1 && desk.hovers[0].size() == 1 && desk.hovers[0][0].x == 1200 && desk.hovers[0][0].y == 700 && desk.early[0] && desk.backs == 1, "Chromium: one movement, from before the finger"); }
  for (const bool browser : {false, true}) { Desk desk; thin(desk); desk.browser = desk.chromium = browser; desk.after = 2; edge::Look look(desk.env()); const auto line = look.look(ask({1207, 700})); require(line && line->aside == (browser ? 40 : 0) && line->wait == (browser ? edge::touchEnded : 0), "the finger is over a browser"); }
  { Desk desk; thin(desk); desk.from = 5000; desk.to = 5001; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && !desk.hovers.empty() && desk.hovers.size() <= size_t(edge::lookTries) && desk.backs == 1, "a line that cannot be dragged"); }
  // The line between two headings of a list: asked about at the heading's lower edge, and the cursor there says how the line really stands.
  { Desk desk; desk.canvas.fill(1000, 704, 1400, 705, 0xcccccc); desk.from = 1205; desk.to = 1209; desk.across = true; edge::Look look(desk.env()); const auto line = look.look(ask({1207, 700}));
    require(line && line->way == Way::upright && line->press.x == 1207 && std::abs(line->press.y - 704) <= 1 && line->shown.left == 1207 && line->shown.right == 1207 && line->shown.top == line->press.y - 12 && line->shown.bottom == line->press.y + 12 && !line->away, "a cursor for the other way: a line that stands that way"); }
  { Desk desk; desk.canvas.fill(1000, 704, 1400, 705, 0xcccccc); desk.canvas.fill(1208, 680, 1209, 720, 0xcccccc); desk.from = 1205; desk.to = 1209; desk.across = true; desk.only = 704; edge::Look look(desk.env()); const auto line = look.look(ask({1207, 701}));
    require(line && line->way == Way::upright && line->shown.top < line->shown.bottom, "the line itself is in the picture too"); }
  { Desk desk; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && desk.hovers.empty() && !desk.backs && desk.pictures == 1, "no line in the picture: the mouse stays where it is"); }
  { Desk desk; thin(desk); desk.closed = true; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && !desk.pictures && desk.hovers.empty(), "a menu is open"); }
  { Desk desk; thin(desk); desk.resting = false; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && !desk.pictures, "the finger is gone already"); }
  { Desk desk; thin(desk); desk.otherWindowFrom = 1201; desk.from = 1200; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})), "never into another window"); for (const auto& moves : desk.hovers) require(moves.back().x >= 1201, "never into another window"); }
  // The cursor of the divider that was dragged a moment ago still stands: that is no answer to the first place asked at.
  { Desk desk; thin(desk); desk.former = Way::upright; desk.from = 5000; desk.to = 5001; desk.after = 4; edge::Look look(desk.env());
    require(!look.look(ask({1207, 700})) && desk.hovers.size() >= 2 && desk.hovers[0].back().x == 1207, "a cursor from before is no answer"); }
  { Desk desk; thin(desk); desk.former = Way::upright; desk.after = 3; edge::Look look(desk.env()); require(look.look(ask({1207, 700})).has_value() && desk.hovers.size() == 2, "after it the divider is found"); }
  // The finger right on that line: first beside it, then the line is found again.
  for (const int x : {1200, 1201, 1198}) { Desk desk; thin(desk); desk.former = Way::upright; desk.after = 3; edge::Look look(desk.env()); const auto line = look.look(ask({x, 700}));
    require(line && line->press.x == 1200 && desk.hovers.size() == 2 && std::abs(desk.hovers[0].back().x - 1200) >= 6, "the line that was just dragged, with the finger on it"); }
  // A program that never changes its cursor says nothing at all.
  { Desk desk; thin(desk); desk.former = Way::upright; desk.stuck = true; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && desk.hovers.size() == 1, "the same cursor everywhere"); }
  // Chromium puts the cursor away while a finger is down; with the first movement the one from before stands there again, until the page has
  // answered. Where there is no line it must not be taken for one (a level edge 4 pixels below the finger, the line far away) ...
  for (const int after : {2, 5, 9}) for (const bool slips : {false, true}) { Desk desk; desk.canvas.fill(1000, 704, 1400, 705, 0xcccccc); desk.chromium = desk.browser = desk.away = true; desk.former = Way::upright; desk.from = 1300; desk.to = 1302; desk.after = after; desk.slips = slips; edge::Look look(desk.env());
    require(!look.look(ask({1207, 700})) && desk.hovers.size() >= 3 && desk.hovers[0].back().y == desk.hovers[2].back().y && std::abs(desk.hovers[1].back().y - 704) >= 6, "the cursor of the line before is no answer of a page"); }
  // That place is asked about again no longer than the page has just taken to answer, when there are others: they need the time.
  { Desk desk; desk.canvas.fill(1000, 704, 1400, 705, 0xcccccc); desk.canvas.fill(1214, 500, 1215, 900, 0xcccccc); desk.chromium = desk.browser = desk.away = true; desk.former = Way::upright; desk.from = 1300; desk.to = 1302; edge::Look look(desk.env());
    require(!look.look(ask({1207, 700})).has_value(), "no line at all"); const auto there = std::count_if(desk.hovers.begin(), desk.hovers.end(), [](const auto& moves) { return moves.back().x == 1207 && std::abs(moves.back().y - 704) <= 1; });
    require(there >= 2 && there <= 5, "a marked row beside the finger leaves time for the line, asked " + std::to_string(there) + " times"); }
  // ... and where there is one it is found all the same: asked, beside it, asked again.
  for (const int after : {1, 2, 5, 9}) for (const int x : {1207, 1200}) { Desk desk; thin(desk); desk.chromium = desk.browser = desk.away = true; desk.former = Way::upright; desk.after = after; edge::Look look(desk.env()); const auto line = look.look(ask({x, 700}));
    require(line && line->way == Way::upright && line->press.x == 1200 && desk.hovers.size() == 3 && std::abs(desk.hovers[1].back().x - 1200) >= 6, "the line of a page after another one"); }
  // The line that was dragged last: nothing shows there, then the arrow does beside it, and after that the line's own cursor.
  for (const int x : {451, 428}) for (const int after : {1, 3}) { Desk desk; desk.canvas = Canvas({250, 500}, 400, 400, 0); besideScrollBar(desk.canvas); desk.scale = 1.25; desk.from = 435; desk.to = 439; desk.after = after; desk.chromium = desk.quiet = true; desk.believed = Way::upright;
    edge::Look look(desk.env()); auto asked = ask({x, 700}); asked.reachX = 30; asked.reachY = 20; const auto line = look.look(asked); require(line && line->way == Way::upright && line->press.x >= 435 && line->press.x <= 439 && desk.backs == 1, "the line dragged last, from " + std::to_string(x)); }
  // Where it is the arrow that stands already, every place is asked once.
  { Desk desk; desk.canvas = Canvas({250, 500}, 400, 400, 0); besideScrollBar(desk.canvas); desk.scale = 1.25; desk.from = 5000; desk.to = 5001; desk.chromium = desk.quiet = true;
    edge::Look look(desk.env()); auto asked = ask({451, 700}); asked.reachX = 30; asked.reachY = 20; require(!look.look(asked), "no line"); std::vector<LONG> places; for (const auto& moves : desk.hovers) if (std::find(places.begin(), places.end(), moves.back().x) == places.end()) places.push_back(moves.back().x);
    require(places.size() >= 2 && look.counts().hovers == places.size(), "asked once at each place"); }
  // The very first cursor is a line's, and nothing is known from before: the same.
  { Desk desk; thin(desk); desk.chromium = desk.browser = desk.away = true; edge::Look look(desk.env()); require(look.look(ask({1207, 700})).has_value() && desk.hovers.size() == 3, "a page that answers at once"); }
  // A page that never answers. But one that drags the line under the finger by itself shows that line's cursor everywhere: it is the line that is seen there.
  { Desk desk; thin(desk); desk.chromium = desk.browser = desk.away = desk.stuck = true; desk.former = Way::upright; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && desk.hovers.size() >= 2, "a page that says nothing"); }
  for (const Way says : {Way::upright, Way::level}) { Desk desk; thin(desk); desk.chromium = desk.browser = desk.away = desk.stuck = true; desk.former = says; edge::Look look(desk.env()); const auto line = look.look(ask({1202, 700})); require(says == Way::upright ? line && line->press.x == 1200 : !line, "the line under the finger"); }
  // Firefox: the lines of its pages are left to the touch; a window's border is not.
  { Desk desk; thin(desk); desk.browser = true; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && !desk.pictures && desk.hovers.empty() && !desk.backs, "Firefox's page"); }
  { Desk desk; thin(desk); desk.browser = true; edge::Line side; side.way = Way::upright; side.border = true; side.press = {1215, 700}; side.shown = {1212, 500, 1212, 900}; side.away = 9; desk.windows = {side}; edge::Look look(desk.env()); const auto line = look.look(ask({1203, 700})); require(line && line->border && line->aside == 40 && line->wait == edge::touchEnded && !desk.pictures, "Firefox's window"); }
  // A page that does not answer at first is told again: a pixel along the line and back, never across it.
  { Desk desk; thin(desk); desk.chromium = true; desk.deaf = 2; edge::Look look(desk.env()); const auto line = look.look(ask({1207, 700}));
    require(line && line->press.x == 1200 && desk.hovers.size() == 3 && look.counts().hovers == 1, "asked again at the same place");
    for (const size_t n : {1, 2}) require(desk.hovers[n].size() == 2 && desk.hovers[n][0].x == 1200 && desk.hovers[n][0].y == 701 && desk.hovers[n][1].x == 1200 && desk.hovers[n][1].y == 700 && desk.early[n], "to and fro along the line"); }
  // The finger goes in the middle of it.
  { Desk desk; thin(desk); desk.canvas.fill(1210, 500, 1211, 900, 0x777777); desk.from = 5000; desk.to = 5001; desk.endsAfter = 1; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})) && desk.hovers.size() == 2, "the finger is lifted: no further place is asked at"); }
  // Borders of windows: nearer than anything else, they are the answer without a picture; farther, the line in between is asked first.
  edge::Line border; border.way = Way::upright; border.border = true; border.press = {1215, 700}; border.shown = {1212, 500, 1212, 900}; border.away = 3;
  { Desk desk; thin(desk); desk.windows = {border}; edge::Look look(desk.env()); const auto line = look.look(ask({1209, 700})); require(line && line->border && !desk.pictures && desk.hovers.empty(), "a border that near"); }
  { Desk desk; thin(desk); border.away = 9; desk.windows = {border}; edge::Look look(desk.env()); const auto line = look.look(ask({1203, 700})); require(line && !line->border && line->press.x == 1200, "a line nearer than the border"); }
  { Desk desk; thin(desk); desk.from = 5000; desk.to = 5001; desk.windows = {border}; edge::Look look(desk.env()); const auto line = look.look(ask({1203, 700})); require(line && line->border, "which is none: the border"); }
  // The border itself is in the picture too, and its window has a cursor for it: left to the border's own rules (none of them: the finger is on the title bar).
  { Desk desk; thin(desk); desk.borderAt = 1200; desk.from = desk.to = 1200; edge::Look look(desk.env()); require(!look.look(ask({1207, 700})), "a border is never a line of the picture"); for (const auto& moves : desk.hovers) require(moves.back().x != 1200, "nor asked as one"); }
  // The thread: a question and its answer, and what it counts.
  { Desk desk; thin(desk); std::mutex mutex; std::condition_variable told; std::vector<std::pair<edge::Asked, edge::Line>> answers;
    auto env = desk.env(); env.answer = [&](const edge::Asked& asked, const edge::Line& line) { { std::lock_guard lock(mutex); answers.push_back({asked, line}); } told.notify_all(); };
    edge::Look look(env); look.ask(ask({1207, 700}));
    { std::unique_lock lock(mutex); require(told.wait_for(lock, std::chrono::seconds(5), [&] { return !answers.empty(); }) && answers[0].first.id == 3 && answers[0].second.press.x == 1200, "answered from its own thread"); }
    edge::Counts counts; for (int n = 0; n < 500 && !counts.lines; ++n) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); counts = look.counts(); }
    require(counts.asked == 1 && counts.lines == 1 && counts.hovers == 1 && !counts.none && look.takeCounts().asked == 1 && look.takeCounts().asked == 0, "counted once"); }
}

// ---- Moves and the drag ----
void drags() {
  using edge::Way;
  const RECT area{0, 0, 1000, 800};
  require(edge::besideAlong({300, 200}, Way::level, 1, area).x == 301 && edge::besideAlong({300, 200}, Way::level, 1, area).y == 200 && edge::besideAlong({300, 799}, Way::upright, 2, area).y == 797, "along the line; never beyond the picture");
  // Before the finger came, and never 0, which would be now.
  require(edge::earlier(5000) == 4999 && edge::earlier(1) == DWORD(-1) && edge::earlier(0) == DWORD(-1) && edge::mouseTo({1, 1}, area, 4999).mi.time == 4999 && edge::leftButton(true, 4999).mi.time == 4999 && !edge::mouseTo({1, 1}, area).mi.time, "the time of the mouse's words");
  edge::Line line; line.way = Way::upright; line.press = {500, 400};
  auto at = edge::dragged(line, {510, 405}, {610, 300}, area); require(at.x == 600 && at.y == 400, "across an upright line only");
  at = edge::dragged(line, {510, 405}, {5, 300}, area); require(at.x == 0, "not beyond the picture");
  line.way = Way::level; at = edge::dragged(line, {510, 405}, {610, 300}, area); require(at.x == 500 && at.y == 295, "across a level one");
  line.way = Way::corner; at = edge::dragged(line, {510, 405}, {610, 300}, area); require(at.x == 600 && at.y == 295, "a corner any way");
  // Over a browser: the touch goes aside first.
  line.way = Way::upright; line.aside = 40;
  auto to = edge::aside(line, {520, 405}, area); require(to[0].x == 560 && to[0].y == 405 && to[1].x == 559 && to[1].y == 405, "to the right, across the page");
  to = edge::aside(line, {509, 405}, area); require(to[0].x == 509 && to[0].y == 445 && to[1].y == 444, "on the line itself: along it");
  to = edge::aside(line, {509, 770}, area); require(to[0].y == 730 && to[1].y == 729, "up where there is no room below");
  to = edge::aside(line, {970, 405}, area); require(to[0].x == 930 && to[0].y == 405, "to the left where there is no room");
  line.border = true; to = edge::aside(line, {505, 405}, area); require(to[0].x == 545 && to[0].y == 405, "a window's border is no page's line");
  line.border = false; line.way = Way::level; line.press = {500, 400}; to = edge::aside(line, {505, 401}, area); require(to[0].x == 545 && to[0].y == 401 && to[1].y == 401, "along a level line");
}

// ---- The worker ----
struct Injected {
  std::mutex mutex; std::vector<std::string> log;
  void note(const std::string& what) { std::lock_guard lock(mutex); log.push_back(what); }
  std::vector<std::string> take() { std::lock_guard lock(mutex); return std::exchange(log, {}); }
};
std::string place(const MOUSEINPUT& input) { return std::to_string(int64_t(input.dx) * 1921 / 65536) + "," + std::to_string(int64_t(input.dy) * 1081 / 65536); }
struct Worker {
  Injected injected; std::mutex mutex; std::vector<std::string> sent;
  std::unique_ptr<Agent> agent;
  Worker(const std::string& extra) {
    agent = std::make_unique<Agent>([](const std::wstring&) {}, [this](bool text, std::vector<uint8_t> bytes) { if (text) { std::lock_guard lock(mutex); sent.emplace_back(bytes.begin(), bytes.end()); } },
      [this](INPUT& input) -> UINT {
        if (input.type != INPUT_MOUSE) { injected.note("key"); return 1; }
        const auto flags = input.mi.dwFlags;
        injected.note(flags & MOUSEEVENTF_LEFTDOWN ? "press" : flags & MOUSEEVENTF_LEFTUP ? "release" : flags & MOUSEEVENTF_MOVE ? "mouse " + place(input.mi) : "other");
        return 1;
      },
      [] { return screen; }, TouchInjectionBackend{[] { return true; }, [this](const std::vector<POINTER_TOUCH_INFO>& frame) -> DWORD {
        for (const auto& contact : frame) { const auto flags = contact.pointerInfo.pointerFlags; if (flags & POINTER_FLAG_DOWN) injected.note("finger down"); else if (flags & POINTER_FLAG_CANCELED) injected.note("finger back"); else if (flags & POINTER_FLAG_UP) injected.note("finger up"); else injected.note("finger " + std::to_string(contact.pointerInfo.ptPixelLocation.x) + "," + std::to_string(contact.pointerInfo.ptPixelLocation.y)); }
        return 0; }});
    agent->inputLatencyTestStream(parsed("{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":\"" + session + "\",\"touchInputProtocol\":\"touch-input-v1\"" + extra + '}'), screen);
  }
  void say(const std::string& message) { agent->localControl(message); }
  void touch(const char* phase, double x, double y, int id = 3) { std::ostringstream out; out.precision(17); out << "{\"type\":\"input\",\"event\":\"touch\",\"contacts\":[{\"id\":" << id << ",\"phase\":\"" << phase << "\",\"x\":" << x / 1920 << ",\"y\":" << y / 1080 << "}]}"; say(out.str()); }
};
std::string joined(const std::vector<std::string>& parts) { std::string all; for (const auto& part : parts) all += (all.empty() ? "" : " | ") + part; return all; }

// The injector itself, without the Agent's look: every place it is asked at is the test's.
struct Hands {
  Injected injected; std::unique_ptr<RemoteInput> input;
  Hands() {
    input = std::make_unique<RemoteInput>([this](INPUT& value) -> UINT {
      const auto flags = value.mi.dwFlags; const DWORD age = GetTickCount() - value.mi.time; if (value.mi.time && (age < 1 || age > 30000)) return 0;
      injected.note((value.mi.time ? "earlier " : "") + (flags & MOUSEEVENTF_LEFTDOWN ? "press" : flags & MOUSEEVENTF_LEFTUP ? "release" : "mouse " + place(value.mi))); return 1; }, false, [] { return screen; },
      TouchInjectionBackend{[] { return true; }, [this](const std::vector<POINTER_TOUCH_INFO>& frame) -> DWORD {
        for (const auto& contact : frame) { const auto flags = contact.pointerInfo.pointerFlags; injected.note(flags & POINTER_FLAG_DOWN ? "finger down" : flags & POINTER_FLAG_CANCELED ? "finger back" : flags & POINTER_FLAG_UP ? "finger up" : "finger " + std::to_string(contact.pointerInfo.ptPixelLocation.x) + "," + std::to_string(contact.pointerInfo.ptPixelLocation.y)); }
        return 0; }});
    input->area(screen);
  }
  bool touch(const char* phase, double x, double y, int id = 3, const std::string& more = "") { std::ostringstream out; out.precision(17); out << "{\"type\":\"input\",\"event\":\"touch\",\"contacts\":[{\"id\":" << id << ",\"phase\":\"" << phase << "\",\"x\":" << x / 1920 << ",\"y\":" << y / 1080 << "}" << more << "]}"; return input->touch(parsed(out.str())); }
  std::optional<edge::Asked> asks(double x, double y, int id = 3) { std::ostringstream out; out.precision(17); out << "{\"type\":\"input\",\"event\":\"edge\",\"id\":" << id << ",\"x\":" << x / 1920 << ",\"y\":" << y / 1080 << ",\"w\":0.00625,\"h\":0.0075}"; return input->edgeAsked(parsed(out.str())); }
  bool takes(int id = 3) { return input->edgeTake(parsed("{\"type\":\"input\",\"event\":\"edgeTake\",\"id\":" + std::to_string(id) + "}")); }
  std::string log() { return joined(injected.take()); }
};
edge::Line upright(LONG x, LONG y, bool chromium = false) { edge::Line line; line.way = edge::Way::upright; line.press = {x, y}; line.shown = {x, 0, x, 1000}; line.chromium = chromium; return line; }
void hands() {
  {
    Hands h; require(!h.asks(960, 540), "no finger is down"); (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540);
    require(asked && asked->finger.x == 960 && asked->finger.y == 540 && asked->reachX == 12 && asked->reachY == 8 && asked->id == 3 && asked->area.right == 1921, "a question about the finger that is down");
    require(h.input->edgeResting(asked->token) && !h.input->edgeResting(asked->token + 1) && !h.asks(960, 540, 4) && !h.input->edgeResting(asked->token), "about another finger there is none, and the former look is over");
  }
  // The whole of it: a look, the line, the taking, the drag, the end.
  {
    Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.log();
    require(h.input->edgeHover(asked->token, {{952, 540}}, false) && h.log() == "mouse 952,540", "the mouse beside the finger");
    h.input->edgeBack(asked->token); const auto back = h.log(); require(back.rfind("mouse ", 0) == 0, "and back: " + back);
    h.input->edgeBack(asked->token); require(h.log().empty(), "once");
    require(h.input->edgeHover(asked->token, {{952, 540}}, true) && h.log() == "earlier mouse 952,540", "over Chromium as if from before the finger");
    h.input->edgeBack(asked->token); const auto early = h.log(); require(early.rfind("earlier mouse ", 0) == 0, "and back the same way: " + early);
    require(!h.takes(), "nothing was found yet");
    require(h.input->edgeFound(asked->token, upright(952, 540)), "found"); (void)h.touch("move", 961, 540); (void)h.log(); require(!h.takes(4), "another finger's");
    require(h.takes() && h.input->edgeHeld() && h.log() == "finger back | mouse 952,540 | press", "the finger's touch is taken back, and the button goes down on the line");
    require(h.input->buttonHeld() && h.input->touchHeld() == 0, "a button is held, no finger");
    (void)h.touch("move", 1000, 560); require(h.log() == "mouse 992,540", "the line goes with the finger, across itself only");
    (void)h.touch("move", 1000, 590); require(h.log().empty(), "nothing when the finger moves along it");
    (void)h.touch("move", 1010, 590, 3, ",{\"id\":9,\"phase\":\"down\",\"x\":0.5,\"y\":0.5}"); require(h.log() == "mouse 1002,540 | finger down", "another finger in the same frame stays a finger");
    (void)h.touch("up", 1010, 590); require(h.log() == "release" && !h.input->edgeHeld() && !h.input->buttonHeld(), "let go");
    (void)h.touch("up", 1, 1); require(h.log().empty(), "its touch is over");
  }
  // Lifted at a new place; taken away by the phone; a reset.
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540)); (void)h.takes(); (void)h.log(); (void)h.touch("up", 900, 540); require(h.log() == "mouse 892,540 | release", "let go at the last place"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540)); (void)h.takes(); (void)h.touch("move", 900, 540); (void)h.log(); (void)h.touch("cancel", 900, 540); require(h.log() == "mouse 952,540 | release", "taken from the hand: back to where it was"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540)); (void)h.takes(); (void)h.touch("move", 900, 540); (void)h.log(); h.input->reset(); require(h.log() == "release" && !h.input->buttonHeld(), "a reset lets go where it is"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540)); (void)h.takes(); (void)h.log(); h.input->area(RECT{0, 0, 1280, 720}); require(h.log() == "release", "so does another size of the picture"); }
  // Chromium, while it takes the mouse for the finger's, and after that.
  {
    Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540, true)); (void)h.log();
    require(h.takes() && h.log() == "finger back | earlier mouse 952,540 | earlier press", "the button as if from before the finger");
    (void)h.touch("move", 970, 540); require(h.log() == "earlier mouse 962,540", "so the movements");
    std::this_thread::sleep_for(penMouseRest + std::chrono::milliseconds(30)); (void)h.touch("move", 980, 540); require(h.log() == "mouse 972,540", "once it listens as ever");
    (void)h.touch("up", 990, 540); require(h.log() == "mouse 982,540 | release", "to the end");
  }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeFound(asked->token, upright(952, 540, true)); (void)h.takes(); (void)h.touch("move", 970, 540); (void)h.log(); (void)h.touch("up", 980, 540); require(h.log() == "earlier mouse 972,540 | earlier release", "a fast drag ends before it listens"); }
  // A browser clicks below a finger whose touch is taken back: it goes aside first and stands still there, and only then is taken back.
  {
    Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); auto line = upright(940, 540, true); line.aside = 40; line.wait = edge::touchEnded; (void)h.input->edgeFound(asked->token, line); (void)h.log();
    const auto from = std::chrono::steady_clock::now(); require(h.takes(), "taken"); const auto took = std::chrono::steady_clock::now() - from;
    auto log = h.injected.take(); log.erase(std::unique(log.begin(), log.end()), log.end());  // a held finger is said again every 50 ms
    require(joined(log) == "finger 1000,540 | finger 999,540 | finger back | earlier mouse 940,540 | earlier press", "the order: " + joined(log));
    require(took >= std::chrono::milliseconds(edge::touchStill + edge::touchEnded - 4), "it stands still in between, and the button waits for its end");
    (void)h.touch("move", 980, 540); require(h.log().ends_with("mouse 960,540"), "the line goes with the finger from where that was");
  }
  // What ends a look: the finger moves off, is lifted (the mouse is back before Windows hears of it), a second finger, a mouse.
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeHover(asked->token, {{952, 540}}, false); (void)h.log(); (void)h.touch("up", 960, 540); const auto log = h.injected.take();
    require(log.size() == 2 && log[0].rfind("mouse ", 0) == 0 && log[1] == "finger up", "the mouse is back before the finger goes up: " + joined(log)); require(!h.input->edgeHover(asked->token, {{952, 540}}, false) && !h.input->edgeFound(asked->token, upright(952, 540)) && h.log().empty(), "and the look does nothing more"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.touch("move", 963, 541); require(h.input->edgeResting(asked->token), "a finger is never quite still"); (void)h.touch("move", 966, 541); require(!h.input->edgeResting(asked->token), "it moves off"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.touch("down", 100, 540, 4); require(!h.input->edgeResting(asked->token) && !h.asks(960, 540), "a second finger"); }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->apply(parsed(R"({"type":"input","event":"move","x":0.1,"y":0.1})")); require(!h.input->edgeResting(asked->token), "a mouse"); }
  { Hands h; (void)h.touch("down", 960, 540); (void)h.input->apply(parsed(R"({"type":"input","event":"button","button":"left","down":true})")); require(!h.asks(960, 540), "a button is held"); }
  // The mouse of a client that holds it is moved by another process (system_input.hpp): the look is over, and the mouse stays where that has put it.
  for (const char* mouse : {R"({"type":"input","event":"move","x":0.1,"y":0.1,"systemInput":true})", R"({"type":"input","event":"moveRelative","dx":1,"dy":1,"systemInput":true})", R"({"type":"input","event":"button","button":"left","down":true,"systemInput":true})",
                            R"({"type":"input","event":"button","button":"left","down":false,"systemInput":true})", R"({"type":"input","event":"wheel","delta":120,"systemInput":true})"}) {
    Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); (void)h.input->edgeHover(asked->token, {{952, 540}}, false); (void)h.log();
    h.input->injectedElsewhere(parsed(mouse)); require(h.log().empty() && !h.input->edgeResting(asked->token) && !h.input->edgeFound(asked->token, upright(952, 540)) && !h.takes(), "the client's mouse, moved elsewhere");
    h.input->edgeBack(asked->token); require(h.log().empty() && h.input->touchHeld() == 1, "and the finger stays one"); (void)h.touch("up", 960, 540); require(h.log() == "finger up", "to its end");
    (void)h.touch("down", 500, 500); require(h.asks(500, 500).has_value(), "the next finger may ask again");
  }
  { Hands h; (void)h.touch("down", 960, 540); const auto asked = h.asks(960, 540); h.input->injectedElsewhere(parsed(R"({"type":"input","event":"key","vk":65,"down":true,"systemInput":true})")); require(h.input->edgeResting(asked->token), "a key ends no look"); }
}
void worker() {
  {
    Worker w(",\"edgeGrabProtocol\":\"edge-grab-v1\""); require(w.agent->edgeGrabTestEnabled(), "granted");
    // Words that are not understood, and a taking without a line, do nothing at all.
    w.touch("down", 960, 540); (void)w.injected.take(); w.say(R"({"type":"input","event":"edgeTake","id":3})"); w.say(R"({"type":"input","event":"edge","id":3,"x":0.5})");
    require(w.injected.take().empty() && !w.agent->edgeGrabTestHeld(), "nothing was named");
    w.touch("up", 960, 540); require(joined(w.injected.take()) == "finger up", "the finger is what it was");
  }
  { Worker w(""); require(!w.agent->edgeGrabTestEnabled(), "not granted"); }
  // The client holds the mouse: all but the fingers goes through the SYSTEM injector, marked. The finger stays this worker's, and its words are heard;
  // not while a button of that mouse is down, and that ends with the button however its release comes.
  {
    Worker w(",\"edgeGrabProtocol\":\"edge-grab-v1\""); int looks = 0; w.agent->edgeGrabTestLook = [&](const edge::Asked& asked) { looks += asked.id == 3 && asked.session == session; };
    const auto asks = [&] { looks = 0; w.say(R"({"type":"input","event":"edge","id":3,"x":0.5,"y":0.5,"w":0.00625,"h":0.0075})"); return looks; };
    w.say(R"({"type":"input","event":"move","x":0.2,"y":0.2,"systemInput":true})"); w.touch("down", 960, 540); require(joined(w.injected.take()) == "finger down" && asks() == 1, "a finger beside a held mouse");
    w.say(R"({"type":"input","event":"edge","id":3,"x":0.5,"y":0.5,"w":0.00625,"h":0.0075,"systemInput":true})"); require(looks == 1, "a marked word is nobody's");
    for (const char* mark : {",\"systemInput\":true", ""}) {
      w.say(R"({"type":"input","event":"button","button":"left","down":true,"systemInput":true})"); require(asks() == 0, "a button of the held mouse is down");
      w.say(std::string(R"({"type":"input","event":"button","button":"left","down":false)") + mark + '}'); require(asks() == 1, "and up");
    }
    w.say(R"({"type":"input","event":"button","button":"left","down":true,"systemInput":true})"); w.say(R"({"type":"input.reset"})"); w.touch("down", 960, 540); require(asks() == 1, "a reset forgets it");
  }
}
}  // namespace
int main() {
  try {
    words(); cursors(); pictures(); borders(); looks(); drags(); hands(); worker();
    std::cout << "edge-grab-v1: " << checks << " checks passed\n"; return 0;
  } catch (const std::exception& error) { std::cerr << "FAILED after " << checks << ": " << error.what() << "\n"; return 1; }
}
