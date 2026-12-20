// Pure checks of ToTBSeamless lossless tiles: TQ1 bit-exact round trip and
// malformed-input rejection, host tile diffing/budgets, and the client
// compositor's invalidation rules. Synthetic pixels only; no capture, encoder,
// relay or real session is involved. (`--screen`, at the end, is a manual probe
// that reads the real screen instead; the fixture run never uses it.)
#include "lossless_tile_source.hpp"
#include <functional>
#include <memory>
#include "capture_scale.hpp"
#include "frame_encode_policy.hpp"
#include "media.hpp"
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <map>
#include <random>
#include <tuple>

namespace {
using namespace multitap;
uint64_t checks = 0;
int scenario = 0;  // which case of a test with many (0: none), said with a failure
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); ++checks; }

// BGRA -> RGBA(alpha 255) expectation of a decoded tile.
bool sameRgb(const uint8_t* bgra, size_t bgraPitch, const uint8_t* rgba, size_t rgbaPitch, uint32_t w, uint32_t h) {
  for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
    const uint8_t* s = bgra + y * bgraPitch + x * 4; const uint8_t* d = rgba + y * rgbaPitch + x * 4;
    if (d[0] != s[2] || d[1] != s[1] || d[2] != s[0] || d[3] != 255) return false;
  }
  return true;
}
void codecRoundTrip() {
  std::mt19937 random(11);
  std::vector<uint8_t> bgra(64 * 64 * 4), rgba(64 * 64 * 4);
  const auto check = [&](uint32_t w, uint32_t h, const char* reason) {
    std::vector<uint8_t> coded; require(lossless::encodeTq1(bgra.data(), 64 * 4, w, h, coded), "Encoder refused a valid tile");
    require(coded.size() <= lossless::maximumTileBytes, "TQ1 exceeded its worst-case bound");
    std::fill(rgba.begin(), rgba.end(), uint8_t(0x5a));
    require(lossless::decodeTq1(coded.data(), coded.size(), w, h, rgba.data(), 64 * 4), "Decoder rejected encoder output");
    require(sameRgb(bgra.data(), 64 * 4, rgba.data(), 64 * 4, w, h), reason);
    // Bytes outside the tile are untouched.
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) if (x >= w || y >= h) for (int c = 0; c < 4; ++c) require(rgba[(y * 64 + x) * 4 + c] == 0x5a, "Decoder wrote outside the tile");
    return coded;
  };
  for (int pattern = 0; pattern < 9; ++pattern) for (uint32_t w : {1u, 2u, 3u, 17u, 63u, 64u}) for (uint32_t h : {1u, 2u, 31u, 64u}) {
    for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) {
      uint8_t* p = bgra.data() + (y * 64 + x) * 4;
      switch (pattern) {
        case 0: p[0] = uint8_t(random()); p[1] = uint8_t(random()); p[2] = uint8_t(random()); break;          // noise (RGB ops)
        case 1: p[0] = p[1] = p[2] = 255; break;                                                                 // flat white (runs)
        case 2: p[0] = uint8_t(x * 4); p[1] = uint8_t(y * 4); p[2] = uint8_t(x + y); break;                       // gradients (diff/luma)
        case 3: p[0] = uint8_t(x % 7 * 30); p[1] = 200; p[2] = uint8_t(y % 3 * 90); break;                        // vertical structure (above)
        case 4: { const uint8_t v = uint8_t(random() % 4 * 60); p[0] = v; p[1] = uint8_t(v / 2); p[2] = 255; break; } // small palette (index)
        case 5: p[0] = uint8_t(255 - x); p[1] = uint8_t(255 - x); p[2] = uint8_t(255 - (x & 1)); break;            // ClearType-like fringes
        case 6: p[0] = uint8_t((x + y) & 1 ? 0 : 255); p[1] = p[0]; p[2] = uint8_t(255 - p[0]); break;             // checkerboard
        case 7: p[0] = uint8_t(random() % 3 + 100); p[1] = uint8_t(random() % 3 + 100); p[2] = uint8_t(random() % 3 + 100); break; // near-flat noise
        default: p[0] = uint8_t(y < 32 ? 10 : 250); p[1] = uint8_t(x < 32 ? 10 : 250); p[2] = uint8_t(x == y ? 0 : 128); break;
      }
      p[3] = uint8_t(random());  // alpha is never coded
    }
    check(w, h, "TQ1 round trip was not bit-exact");
  }
  // Rejections never write outside and never accept garbage as a tile.
  for (uint32_t y = 0; y < 64; ++y) for (uint32_t x = 0; x < 64; ++x) { uint8_t* p = bgra.data() + (y * 64 + x) * 4; p[0] = uint8_t(x * 3); p[1] = uint8_t(y); p[2] = uint8_t(x ^ y); }
  std::vector<uint8_t> coded; lossless::encodeTq1(bgra.data(), 256, 64, 64, coded);
  for (size_t cut : {size_t(0), size_t(1), coded.size() / 2, coded.size() - 1}) require(!lossless::decodeTq1(coded.data(), cut, 64, 64, rgba.data(), 256), "Truncated TQ1 accepted");
  auto longer = coded; longer.push_back(0); require(!lossless::decodeTq1(longer.data(), longer.size(), 64, 64, rgba.data(), 256), "Over-long TQ1 accepted");
  const uint8_t aboveFirstRow[] = {0xff, 3}; require(!lossless::decodeTq1(aboveFirstRow, 2, 8, 8, rgba.data(), 256), "Copy-from-above on the first row accepted");
  const uint8_t runOverflow[] = {0xc0 | 61, 0xc0 | 61}; require(!lossless::decodeTq1(runOverflow, 2, 8, 8, rgba.data(), 256), "Run beyond the tile accepted");
  require(!lossless::decodeTq1(coded.data(), coded.size(), 65, 64, rgba.data(), 65 * 4), "Oversized tile accepted");
  std::mt19937 fuzz(5);
  for (int n = 0; n < 4000; ++n) {
    std::vector<uint8_t> junk(1 + fuzz() % 200); for (auto& b : junk) b = uint8_t(fuzz());
    std::vector<uint8_t> guard(64 * 64 * 4 + 64, 0x33);
    (void)lossless::decodeTq1(junk.data(), junk.size(), 1 + fuzz() % 64, 1 + fuzz() % 64, guard.data(), 64 * 4);
    for (size_t i = 64 * 64 * 4; i < guard.size(); ++i) require(guard[i] == 0x33, "Fuzzed TQ1 wrote past its destination");
  }
}

// A BGRA frame with deterministic content per "scene" value.
struct Canvas {
  int width, height; std::vector<uint8_t> bgra;
  Canvas(int w, int h) : width(w), height(h), bgra(size_t(w) * h * 4, 255) {}
  void fill(int x0, int y0, int x1, int y1, uint8_t b, uint8_t g, uint8_t r) {
    for (int y = std::max(0, y0); y < std::min(height, y1); ++y) for (int x = std::max(0, x0); x < std::min(width, x1); ++x) { auto* p = &bgra[(size_t(y) * width + x) * 4]; p[0] = b; p[1] = g; p[2] = r; p[3] = 255; }
  }
  void texture(int seed) { for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) { auto* p = &bgra[(size_t(y) * width + x) * 4]; p[0] = uint8_t((x * 7 + seed) ^ y); p[1] = uint8_t(x + y * 3 + seed * 5); p[2] = uint8_t((x ^ (y * 5)) + seed); p[3] = 255; } }
};

// Simulated client: a "video" frame is the source with a visible distortion,
// so tile pixels (exact) and video pixels are distinguishable.
struct Client {
  lossless::Compositor compositor; std::vector<uint8_t> published; bool havePublished = false; uint64_t republishes = 0;
  Client(int w, int h) { require(compositor.Configure(uint32_t(w), uint32_t(h)), "Compositor configuration"); published.resize(size_t(w) * h * 4); }
  static std::vector<uint8_t> video(const Canvas& source) {
    std::vector<uint8_t> rgba(source.bgra.size());
    for (size_t i = 0; i < source.bgra.size(); i += 4) { rgba[i] = uint8_t(source.bgra[i + 2] ^ 1); rgba[i + 1] = source.bgra[i + 1]; rgba[i + 2] = source.bgra[i]; rgba[i + 3] = 255; }
    return rgba;
  }
  void tile(const std::vector<uint8_t>& payload) {
    require(offer(payload) == lossless::Compositor::Outcome::accepted, "Valid tile packet rejected");
  }
  // Like the engine: whatever the compositor makes of it (a gap poisons).
  lossless::Compositor::Outcome offer(const std::vector<uint8_t>& payload) {
    const auto outcome = compositor.Accept(payload.data(), payload.size());
    if (compositor.republishPending() && havePublished) { compositor.ComposeAdded(published.data(), size_t(compositor.width()) * 4); ++republishes; }
    return outcome;
  }
  void decoded(std::vector<uint8_t> rgba, uint64_t pts) {
    if (compositor.active()) compositor.ComposeDecoded(rgba.data(), size_t(compositor.width()) * 4, pts);
    published = std::move(rgba); havePublished = true;
  }
};
// Every published pixel is exact content of `source` (or of `alternative`) or
// the video pixel of `video`: never content older than the shown video frame.
void requireNoStale(const Client& client, const Canvas& source, const Canvas& video, const Canvas* alternative, const char* reason) {
  for (size_t i = 0; i < source.bgra.size(); i += 4) {
    const uint8_t* d = &client.published[i];
    const auto same = [&](const Canvas& c, uint8_t flip) { const uint8_t* s = &c.bgra[i]; return d[0] == uint8_t(s[2] ^ flip) && d[1] == s[1] && d[2] == s[0]; };
    if (!same(source, 0) && !same(video, 1) && !(alternative && same(*alternative, 0))) throw std::runtime_error(reason);
  }
  ++checks;
}
bool exact(const Client& client, const Canvas& source) {
  for (size_t i = 0; i < source.bgra.size(); i += 4) if (client.published[i] != source.bgra[i + 2] || client.published[i + 1] != source.bgra[i + 1] || client.published[i + 2] != source.bgra[i]) return false;
  return true;
}

// Host source + policy + simulated client over a scripted scene.
struct Loop {
  Canvas canvas; host::LosslessTileSource source; host::FrameEncodePolicy policy; Client client; host::ParallelWork helper;
  uint64_t now = 0, videos = 0, packets = 0; size_t tileBytes = 0, maxPacket = 0;
  Loop(int w, int h, host::LosslessSettings settings) : canvas(w, h), source(uint32_t(w), uint32_t(h), settings), policy(size_t(w) * h * 3 / 2), client(w, h) {}
  std::vector<uint8_t> nv12() const { std::vector<uint8_t> value(size_t(canvas.width) * canvas.height * 3 / 2); host::bgraToNv12(canvas.bgra.data(), value.data(), canvas.width, canvas.height); return value; }
  void tick(std::optional<std::vector<host::capture::PixelRect>> dirty = std::nullopt) {
    now += 16667;
    host::BufferComposedFrame frame(canvas.bgra.data(), canvas.width, canvas.height, dirty);
    const auto frameBytes = nv12(); bool encoded = false;
    const auto result = host::losslessTick(source, helper, frame, policy, frameBytes, now, [&] { encoded = true; });
    const auto& decision = result.decision;
    require(decision.submit == encoded, "Encode call does not match the decision");
    require(!result.payload || !lossless::read16(result.payload->data() + 20) || decision.submit, "A drop was not accompanied by a video frame");
    if (const auto& payload = result.payload) {
      require(payload->size() <= 256 * 1024, "Tile packet exceeded its bound"); ++packets; tileBytes += payload->size(); maxPacket = std::max(maxPacket, payload->size());
      client.tile(*payload);
      // Before the tick's video: new tiles carry current content, pending drops
      // still show the content of the shown video frame.
      if (client.havePublished) requireNoStale(client, canvas, shown, &shown, "Republished composite shows content older than the shown video");
      if (client.havePublished) {  // every tile added by this packet is exactly the current frame
        const uint8_t* p = payload->data(); size_t at = lossless::headerBytes + size_t(lossless::read16(p + 20)) * 2;
        for (uint32_t n = 0; n < lossless::read16(p + 22); ++n) {
          const uint32_t index = lossless::read16(p + at);
          // A move and its rectangles wait for this tick's frame (checked after it, by exact()).
          if (index == lossless::noTile || client.compositor.waiting()) { at += lossless::addHeaderBytes + lossless::read32(p + at + 4); continue; }
          const auto r = lossless::tileRect(index, uint32_t(canvas.width), uint32_t(canvas.height));
          require(sameRgb(&canvas.bgra[(size_t(r.y) * canvas.width + r.x) * 4], size_t(canvas.width) * 4, &client.published[(size_t(r.y) * canvas.width + r.x) * 4], size_t(canvas.width) * 4, r.width, r.height), "An added tile did not carry the current pixels");
          at += lossless::addHeaderBytes + lossless::read32(p + at + 4);
        }
      }
    }
    if (decision.submit) { require(policy.output(now, !policy.hasUsableIdr(), now, 100), "Synthetic output"); ++videos; client.decoded(Client::video(canvas), now); shown = canvas; }
    if (client.havePublished && decision.submit) requireNoStale(client, canvas, canvas, nullptr, "A stale lossless tile overlaid newer video");
  }
  void until(int maximum) { for (int n = 0; n < maximum && !exact(client, canvas); ++n) tick(); }
  Canvas shown{1, 1};
  // Agent::stream's tick (losslessStreamTick): tiles while `wanted`, else
  // retired with a forced video frame and then plain video; `force` is a
  // requested IDR; `deliver` false loses this tick's tile packet in transit.
  bool retired = false; std::vector<uint8_t> lastPayload;
  // Loses the tile packets it says true for (in transit), like `deliver` false.
  std::function<bool(const std::vector<uint8_t>&)> lose;
  // tiles-keep-v1: the client gave a message up and waits for the answer (udp_media.hpp,
  // Receiver): no video reaches its decoder, and of the tile packets only one that names
  // the packet it follows.
  bool waiting = false, answering = false;
  // A client that does not keep, after a lost packet that carried drops: it shows the old tile
  // over newer video until the next tile packet poisons it (the cost tiles-keep-v1 removes).
  bool staleExpected = false;
  // The tick that answers a LOSS, as the client gets it: its receiver still waits, so of this
  // tick's tile packet only one that names the packet it follows arrives (the Host's send
  // queue keeps no other in front of the answer either, udp_media.hpp), then the answer's
  // video, which ends the wait. `deliver` false loses that tile packet on the way.
  void answer(bool wanted = true, bool deliver = true) { waiting = answering = true; streamTick(wanted, true, deliver); waiting = answering = false; }
  void streamTick(bool wanted, bool force = false, bool deliver = true) {
    now += 16667;
    host::BufferComposedFrame frame(canvas.bgra.data(), canvas.width, canvas.height);
    const auto frameBytes = nv12(); bool encoded = false;
    const auto result = host::losslessStreamTick(source, retired, wanted, helper, frame, policy, frameBytes, now, [&] { encoded = true; }, force);
    host::FrameEncodeDecision decision;
    if (result) {
      decision = result->decision;
      if (result->payload) {
        ++packets; lastPayload = *result->payload;
        const bool held = waiting && !lossless::isBasedTilePayload(result->payload->data(), result->payload->size());
        if (deliver && !held && !(lose && lose(*result->payload))) client.offer(*result->payload);
      }
    } else { decision = policy.prepare(frameBytes, now, force); encoded = decision.submit; }
    require(decision.submit == encoded, "Encode call does not match the decision");
    if (decision.submit) { require(policy.output(now, !policy.hasUsableIdr(), now, 100), "Synthetic output"); ++videos; if (!waiting || answering) { client.decoded(Client::video(canvas), now); shown = canvas; } }
    if (client.havePublished && decision.submit && (!waiting || answering) && !staleExpected) requireNoStale(client, canvas, canvas, nullptr, "A stale lossless tile overlaid newer video");
  }
  void settle(int maximum) { for (int n = 0; n < maximum && !exact(client, canvas); ++n) streamTick(true); }
  // The capture's composed view shows `view` while the encoder gets the picture
  // of `canvas`: a view that no longer follows the capture.
  void divergentTick(const Canvas& view, std::optional<std::vector<host::capture::PixelRect>> dirty = std::nullopt) {
    now += 16667;
    host::BufferComposedFrame frame(view.bgra.data(), view.width, view.height, dirty);
    const auto frameBytes = nv12(); bool encoded = false;
    const auto result = host::losslessTick(source, helper, frame, policy, frameBytes, now, [&] { encoded = true; });
    require(result.decision.submit == encoded, "Encode call does not match the decision");
    if (result.payload) {
      ++packets; client.tile(*result.payload);
      if (client.havePublished) requireNoStale(client, canvas, shown, &shown, "A tile that is not the encoder's picture was republished");
    }
    if (result.decision.submit) { require(policy.output(now, !policy.hasUsableIdr(), now, 100), "Synthetic output"); ++videos; client.decoded(Client::video(canvas), now); shown = canvas; }
    if (client.havePublished && result.decision.submit) requireNoStale(client, canvas, canvas, nullptr, "A tile that is not the encoder's picture overlaid its video");
  }
};

host::LosslessSettings deterministic() { auto value = host::LosslessSettings::forBitrate(12000000); value.tickBudgetMs = 0; return value; }

void tileSourceDiffing() {
  // Settle, exact equality, then single-byte and NV12-invisible changes.
  Loop loop(640, 360, deterministic()); loop.canvas.texture(1);
  loop.until(240);
  require(loop.source.presentTiles() == loop.source.tileCount() && exact(loop.client, loop.canvas), "Static frame did not become lossless and exact");
  for (int n = 0; n < 10; ++n) loop.tick();
  const auto videosBefore = loop.videos;
  // One blue-channel step on a white pixel is invisible in BT.601 NV12, yet a BGRA change.
  loop.canvas.fill(0, 64, 64, 128, 255, 255, 255); loop.until(240); for (int n = 0; n < 70; ++n) loop.tick();
  const auto settled = loop.videos;
  {
    const auto before = loop.nv12();
    loop.canvas.bgra[(size_t(100) * 640 + 10) * 4] = 254;
    require(before == loop.nv12(), "Fixture change was visible in NV12");
  }
  loop.tick();
  require(!loop.source.present((100 / 64) * lossless::tileColumns(640)), "A changed lossless tile was not dropped");
  require(loop.videos == settled + 1 && settled >= videosBefore, "The drop did not force exactly one video frame");
  loop.until(120);
  require(exact(loop.client, loop.canvas), "Changed tile did not return to exact lossless");
  // Dirty hint: an empty hint means no comparison; a real change is still caught where hinted.
  for (int n = 0; n < 5; ++n) loop.tick();
  const auto packets = loop.packets;
  for (int n = 0; n < 20; ++n) loop.tick(std::vector<host::capture::PixelRect>{});
  require(loop.packets == packets, "Static ticks with an empty dirty hint produced tile packets");
  loop.canvas.fill(10, 10, 20, 20, 0, 0, 255);
  loop.tick(std::vector<host::capture::PixelRect>{{10, 10, 20, 20}});
  // A small visible change: its tile is replaced with this tick's content in
  // the same packet (quickTiles), never left as video.
  require(loop.source.present(0) && exact(loop.client, loop.canvas), "Hinted small change was not exact on its own tick");
  for (int n = 0; n < 60 && !exact(loop.client, loop.canvas); ++n) loop.tick(std::vector<host::capture::PixelRect>{});
  require(exact(loop.client, loop.canvas), "Hinted change did not settle to exact");
}

// Typing: every glyph (a small change) is pixel-identical on the very tick it
// appears, and the tile bytes stay inside the token bucket.
void smallChangesAreExactAtOnce() {
  auto settings = deterministic();
  Loop loop(1280, 720, settings); loop.canvas.texture(5);
  loop.until(400);
  require(exact(loop.client, loop.canvas), "Initial frame was not exact before typing");
  const auto bytes0 = loop.tileBytes; int ticks = 0;
  for (int glyph = 0; glyph < 40; ++glyph) {
    // A 9x14 glyph after the previous one on a line; one tick in three.
    const int x = 40 + glyph * 10, y = 300;
    loop.canvas.fill(x, y, x + 9, y + 14, uint8_t(glyph * 5), 20, 30);
    loop.tick(); ++ticks;
    require(exact(loop.client, loop.canvas), "A typed glyph was shown as video, not exact, on its tick");
    loop.tick(); loop.tick(); ticks += 2;
    require(exact(loop.client, loop.canvas), "A typed line was not exact between glyphs");
  }
  const double seconds = ticks * 16667 / 1e6;
  require(double(loop.tileBytes - bytes0) <= double(settings.burstBytes) + double(settings.rateBytesPerSecond) * seconds + double(lossless::maximumTileBytes + 64), "Typing tiles exceeded the token bucket");
}

// tiles-hold-v1: something moves on the desktop all the while. Held, no tile packet leaves but the ones that take
// tiles away; what is shown stays right (Loop compares every tick), and afterwards everything is exact again.
void holdStopsTilePackets() {
  Loop loop(1280, 720, deterministic()); loop.canvas.texture(5); loop.until(400); int at = 0;
  const auto move = [&] { loop.canvas.fill(200, 200, 300, 260, 250, 250, 250); loop.canvas.fill(200 + at % 80, 210, 216 + at % 80, 250, uint8_t(at), 40, 90); ++at; loop.tick(); };
  const auto count = [&](int ticks) { const auto before = loop.packets; for (int n = 0; n < ticks; ++n) move(); return loop.packets - before; };
  require(count(60) >= 15, "Fixture: a desktop with something moving on it sends tile packets all the time");
  loop.source.hold(500000); require(loop.source.held(), "A hold did not begin");
  const auto added = loop.source.stats().addedTiles, held = count(28);
  // One when the hold begins, and one for each tile the bar then comes to.
  require(loop.source.stats().addedTiles == added && held <= 3, "Tiles left while they were held");
  require(count(60) >= 15 && !loop.source.held(), "Tiles did not come back after the hold");
  loop.source.hold(5000000); count(5); loop.source.release(); require(!loop.source.held() && count(60) >= 15, "The key frame did not end the hold");
  // A large change under a hold is video, and exact once the hold is over.
  loop.source.hold(400000); loop.canvas.fill(100, 100, 1000, 550, 200, 40, 90); for (int n = 0; n < 20; ++n) loop.tick();
  require(!exact(loop.client, loop.canvas), "A held change went out as tiles"); loop.until(120); require(exact(loop.client, loop.canvas), "A held change never became exact");
}

// A large change is video while it lasts; once the whole picture stops for
// stillTicks ticks it becomes exact after stillSettleUs, not settleUs.
void largeChangeSettlesWhenStill() {
  auto settings = deterministic();
  Loop loop(1280, 720, settings); loop.canvas.texture(6);
  loop.until(400);
  require(exact(loop.client, loop.canvas), "Initial frame was not exact before the large change");
  // The first settle spent the token bucket; a still half second refills it.
  for (int n = 0; n < 30; ++n) loop.tick();
  loop.canvas.fill(100, 100, 1000, 550, 200, 40, 90);  // ~120 tiles: not a small change
  loop.tick();
  require(!exact(loop.client, loop.canvas), "A large change was sent losslessly at once (it should be video first)");
  int ticks = 1; while (!exact(loop.client, loop.canvas) && ticks < 60) { loop.tick(); ++ticks; }
  require(exact(loop.client, loop.canvas), "The large change never became exact");
  const int bound = int(settings.stillTicks) + int((settings.stillSettleUs + 16666) / 16667) + 3;
  require(ticks <= bound, "A stopped large change waited for settleUs instead of the still-screen settle");
}

// tiles-v2 (moves): a pane of text that scrolls stays pixel-identical on every
// tick of the scroll, with a tinted line that stays under the pointer and a
// scroll bar whose thumb creeps; after a jump too large to send it is video,
// and it becomes exact again while it still scrolls.
struct ScrollScene {
  static constexpr int paneX = 70, paneY = 90, paneW = 1060, paneH = 560, barW = 14;  // edges off the tile grid
  Canvas chrome{1280, 720};
  ScrollScene() { chrome.texture(9); }
  static uint32_t mix(uint32_t a, uint32_t b) { uint32_t h = a * 0x9e3779b1u ^ (b + 0x85ebca6bu); h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; return h; }
  void paint(Canvas& canvas, int offset, int thumb) const {
    canvas.bgra = chrome.bgra;
    for (int y = paneY; y < paneY + paneH; ++y) for (int x = paneX; x < paneX + paneW; ++x) {
      auto* p = &canvas.bgra[(size_t(y) * canvas.width + x) * 4];
      if (x >= paneX + paneW - barW) { const bool on = y - paneY >= thumb && y - paneY < thumb + 80; p[0] = p[1] = p[2] = on ? 120 : 205; continue; }
      const int row = y - paneY + offset;
      const bool ink = row % 20 < 12 && mix(uint32_t(x / 2), uint32_t(row / 2)) % 4 == 0;
      const bool tinted = y - paneY >= 200 && y - paneY < 224;  // the line under the pointer
      p[0] = ink ? uint8_t(32 + mix(uint32_t(row / 20), 7) % 3 * 40) : 255; p[1] = ink ? 32 : tinted ? 232 : 255; p[2] = ink ? 32 : tinted ? 204 : 255;
    }
  }
};
void requireExact(const Loop& loop, const host::LosslessTileSource::Stats& since, const std::string& reason) {
  if (exact(loop.client, loop.canvas)) { ++checks; return; }
  int x0 = loop.canvas.width, y0 = loop.canvas.height, x1 = 0, y1 = 0;
  for (int y = 0; y < loop.canvas.height; ++y) for (int x = 0; x < loop.canvas.width; ++x) {
    const size_t i = (size_t(y) * loop.canvas.width + x) * 4;
    if (loop.client.published[i] != loop.canvas.bgra[i + 2] || loop.client.published[i + 1] != loop.canvas.bgra[i + 1]) { x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x + 1); y1 = std::max(y1, y + 1); }
  }
  const auto& s = loop.source.stats();
  throw std::runtime_error(reason + ": pixels " + std::to_string(x0) + "," + std::to_string(y0) + " to " + std::to_string(x1) + "," + std::to_string(y1) + "; moves " + std::to_string(s.moves - since.moves) +
      ", not sent " + std::to_string(s.moveRefusals - since.moveRefusals) + ", came back " + std::to_string(s.growTiles - since.growTiles) + ", dropped " + std::to_string(s.droppedTiles - since.droppedTiles) +
      ", mismatched " + std::to_string(s.mismatchTiles - since.mismatchTiles));
}
// A jump can leave most of the pane on screen even though the exposed
// strip costs more than one packet. Only unchanged or exactly moved tiles
// may survive. Loop::tick checks the entire composite for stale pixels.
void scrollBeyondStripBudget() {
  ScrollScene scene;
  for (const int dy : {160, -160}) {
    auto settings = deterministic();
    settings.moves = true;
    settings.movePacketBytes = 16 * 1024;
    Loop loop(1280, 720, settings);
    scene.paint(loop.canvas, 4000, 100);
    loop.until(400);
    require(exact(loop.client, loop.canvas), "Initial page incomplete");
    for (int n = 0; n < 30; ++n) loop.tick();
    const auto before = loop.source.presentTiles();
    const auto bytes = loop.tileBytes;
    int offset = 4000 + dy;
    scene.paint(loop.canvas, offset, 103);
    loop.tick();
    const auto kept = loop.source.presentTiles();
    require(kept * 3 >= before * 2 && kept < before,
            ("Over-budget scroll " + std::to_string(dy) + " kept " + std::to_string(kept) + "/" + std::to_string(before) + " tiles").c_str());
    require(loop.source.stats().moves == 1 && loop.source.stats().moveBytes <= settings.movePacketBytes &&
            loop.tileBytes - bytes <= settings.movePacketBytes, "Scroll resent the exposed strip");
    require(!loop.client.compositor.poisoned() && loop.client.compositor.stats().presentTiles == kept, "Scroll disagreed about surviving tiles");
    for (int n = 1; n <= 40 && !exact(loop.client, loop.canvas); ++n) {
      offset += dy > 0 ? 2 : -2;
      scene.paint(loop.canvas, offset, 103);
      loop.tick();
    }
    require(exact(loop.client, loop.canvas), "Slow scrolling did not restore the page");

    // Lose a packet containing both a move and the drops for its new strip.
    // The answer must invalidate everything it touched, even the overlap.
    for (int n = 0; n < 30; ++n) loop.streamTick(true);
    const auto moves = loop.source.stats().moves;
    const auto from = loop.source.sequence() + 1;
    scene.paint(loop.canvas, offset - dy, 100);
    loop.waiting = true;
    loop.streamTick(true, false, false);
    require(loop.source.stats().moves == moves + 1 && loop.source.presentTiles() < before,
            "Fixture did not lose a partial move");
    loop.source.lost(from); loop.answer();
    require(!loop.client.compositor.poisoned() && loop.client.compositor.stats().rebases == 1 &&
            loop.client.compositor.presentTiles() == loop.source.presentTiles(), "Lost partial move did not rebase");
    loop.settle(400);
    require(exact(loop.client, loop.canvas), "Lost partial move did not settle to exact");
  }
  // No room even for the corrections inside the overlap.
  auto settings = deterministic();
  settings.moves = true;
  settings.movePacketBytes = lossless::addHeaderBytes + lossless::moveBytes;
  Loop loop(1280, 720, settings);
  scene.paint(loop.canvas, 4000, 100); loop.until(400);
  scene.paint(loop.canvas, 4160, 103); loop.tick();
  require(loop.source.stats().moves == 0 && loop.source.stats().moveRefusals == 1, "Uncorrected overlap was sent");
}
void scrollingStaysExact() {
  auto settings = deterministic(); settings.moves = true;
  ScrollScene scene; Loop loop(1280, 720, settings);
  int offset = 4000, thumb = 100;
  scene.paint(loop.canvas, offset, thumb);
  loop.until(400);
  require(exact(loop.client, loop.canvas), "The page was not exact before the scroll");
  for (int n = 0; n < 30; ++n) loop.tick();  // the first settle spent the token bucket
  const auto before = loop.source.stats(); const auto bytes0 = loop.tileBytes; int ticks = 0;
  const int steps[] = {3, 7, 12, 20, 33, 20, 9, 4, 1, 1, 64, 5, -6, -15, -40, -8, -2, 17, 17, 2};
  for (int round = 0; round < 3; ++round) for (const int dy : steps) {
    offset += dy; if (++ticks % 4 == 0) thumb += dy > 0 ? 1 : -1;
    scene.paint(loop.canvas, offset, thumb);
    loop.tick();
    requireExact(loop, before, "A scrolling pane was shown as video, not exact, on tick " + std::to_string(ticks) + " (by " + std::to_string(dy) + ")");
  }
  const auto stats = loop.source.stats();
  require(stats.moves - before.moves == uint64_t(ticks) && stats.moveRefusals == before.moveRefusals, "A tick of the scroll was not sent as a move");
  require(stats.mismatchTiles == before.mismatchTiles, "A moved tile did not match the encoder's picture");
  require(loop.client.compositor.stats().moves == stats.moves && !loop.client.compositor.poisoned(), "The client did not apply every move");
  const double seconds = ticks * 16667 / 1e6;
  require(double(loop.tileBytes - bytes0) <= double(settings.burstBytes) + double(settings.rateBytesPerSecond) * seconds + double(lossless::maximumTileBytes + 64), "Scroll tiles exceeded the token bucket");
  // Between two steps of the wheel nothing changes and nothing is sent.
  const auto packets = loop.packets; for (int n = 0; n < 5; ++n) loop.tick();
  require(loop.packets == packets && exact(loop.client, loop.canvas), "A resting page after a scroll was not left alone");
  // A page down whose new rows fit the budget: one move, exact at once.
  offset += 430; scene.paint(loop.canvas, offset, thumb); loop.tick();
  require(loop.source.stats().moves == stats.moves + 1 && exact(loop.client, loop.canvas), "A jump inside the budget was not exact on its tick");
  require(!loop.client.compositor.poisoned(), "The client stopped compositing during the scroll");
  // The same jump with more new pixels than a move may carry: video, as before moves.
  auto narrow = settings; narrow.movePacketBytes = 16 * 1024;
  Loop tight(1280, 720, narrow); offset = 4000;
  scene.paint(tight.canvas, offset, thumb); tight.until(400);
  for (int n = 0; n < 30; ++n) tight.tick();
  offset += 430; scene.paint(tight.canvas, offset, thumb); tight.tick();
  require(tight.source.stats().moves == 0 && tight.source.stats().moveRefusals == 1 && !exact(tight.client, tight.canvas), "A jump beyond the budget was sent as a move");
  // It goes on slowly: the pane comes back tile row by tile row while it scrolls, then stays.
  int waited = 0;
  for (; waited < 240; ++waited) { offset += 2; scene.paint(tight.canvas, offset, thumb); tight.tick(); if (exact(tight.client, tight.canvas)) break; }
  requireExact(tight, host::LosslessTileSource::Stats{}, "A pane that kept scrolling never became exact again");
  require(waited < 240 && tight.source.stats().growTiles > 0, "A pane that kept scrolling never became exact again");
  const auto back = tight.source.stats();
  for (int n = 0; n < 20; ++n) {
    offset += 2; scene.paint(tight.canvas, offset, thumb); tight.tick();
    requireExact(tight, back, "A pane that came back while scrolling did not stay exact (tick " + std::to_string(n) + " after " + std::to_string(waited) + ")");
  }
  require(tight.source.stats().moves == back.moves + 20 && tight.source.stats().droppedTiles - back.droppedTiles <= 20 * 4, "A pane that came back was dropped again while it scrolled");
  require(!tight.client.compositor.poisoned(), "The client stopped compositing while the pane came back");
  // The client stops asking during the session (an app that found moves too slow):
  // from the next tick a scroll is video again, and tiles come back when it rests.
  {
    const auto asked = loop.source.stats();
    loop.source.moves(false);
    offset += 5; scene.paint(loop.canvas, offset, thumb); loop.tick();
    require(loop.source.stats().moves == asked.moves && !exact(loop.client, loop.canvas), "A move was sent after the client stopped asking");
    loop.until(400);
    require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned(), "The page did not settle after moves were turned off");
    loop.source.moves(true);
    for (int n = 0; n < 30; ++n) loop.tick();
    offset += 5; scene.paint(loop.canvas, offset, thumb); loop.tick();
    require(loop.source.stats().moves == asked.moves + 1 && exact(loop.client, loop.canvas), "Moves did not come back when the client asked again");
  }
  // Off (a client that did not ask): the same scroll is video on every tick, as released.
  Loop plain(1280, 720, deterministic()); offset = 4000;
  scene.paint(plain.canvas, offset, thumb); plain.until(400);
  for (int n = 0; n < 30; ++n) plain.tick();
  for (const int dy : steps) { offset += dy; scene.paint(plain.canvas, offset, thumb); plain.tick(); require(!exact(plain.client, plain.canvas), "A scroll was exact without moves"); }
  require(plain.source.stats().moves == 0 && plain.client.compositor.stats().moves == 0, "A move was sent to a client that did not ask");
}

// SSE2 bilinear upscaling equals its scalar definition byte for byte and only
// writes the requested rectangle.
void upscalerMatchesReference() {
  std::mt19937 random(3);
  const std::array<uint32_t, 4> cases[] = {{320, 180, 480, 270}, {64, 36, 97, 55}, {2, 2, 5, 7}, {100, 50, 100, 50}, {33, 17, 99, 51}, {640, 360, 1280, 720}, {1920, 724, 2948, 1112}};
  for (const auto& [sw, sh, tw, th] : cases) {
    std::vector<uint8_t> source(size_t(sw) * sh * 4); for (size_t i = 0; i < source.size(); ++i) source[i] = i % 4 == 3 ? 255 : uint8_t(random());
    video::BilinearUpscaler upscaler; require(upscaler.Configure(sw, sh, tw, th), "Upscaler configuration");
    std::vector<uint8_t> simd(size_t(tw) * th * 4, 0x77), reference(simd.size(), 0x77);
    std::vector<std::array<uint32_t, 4>> rects{{0, 0, tw, th}};
    for (int n = 0; n < 6; ++n) { const uint32_t x0 = random() % tw, y0 = random() % th; rects.push_back({x0, y0, x0 + 1 + random() % (tw - x0), y0 + 1 + random() % (th - y0)}); }
    for (const auto& [x0, y0, x1, y1] : rects) {
      std::fill(simd.begin(), simd.end(), uint8_t(0x77)); std::fill(reference.begin(), reference.end(), uint8_t(0x77));
      upscaler.Resample(source.data(), size_t(sw) * 4, simd.data(), size_t(tw) * 4, x0, y0, x1, y1);
      video::BilinearUpscaler::ReferenceResample(source.data(), size_t(sw) * 4, sw, sh, reference.data(), size_t(tw) * 4, tw, th, x0, y0, x1, y1);
      require(simd == reference, "SIMD bilinear upscale differs from its scalar definition");
    }
    if (sw == tw && sh == th) { upscaler.Resample(source.data(), size_t(sw) * 4, simd.data(), size_t(tw) * 4, 0, 0, tw, th); require(simd == source, "1:1 upscale was not the identity"); }
  }
  video::BilinearUpscaler invalid; require(!invalid.Configure(320, 180, 300, 180) && !invalid.Configure(1, 180, 300, 180), "Downscale/degenerate upscaler accepted");
}

// Scaled source (legacy encoder smaller than the remote): tiles in source
// coordinates, video upscaled elsewhere, drops at their video pts.
void scaledCompositorRules() {
  const uint32_t vw = 320, vh = 180, sw = 480, sh = 270; Canvas source{int(sw), int(sh)}; source.texture(5);
  std::mt19937 random(8);
  const auto video = [&] { std::vector<uint8_t> v(size_t(vw) * vh * 4); for (size_t i = 0; i < v.size(); ++i) v[i] = i % 4 == 3 ? 255 : uint8_t(random()); return v; };
  const auto payload = [&](uint32_t w, uint32_t h, uint32_t sequence, uint64_t dropPts, std::vector<uint16_t> drops, std::vector<uint16_t> adds) {
    lossless::PayloadBuilder builder(w, h, sequence, dropPts, drops);
    for (const auto i : adds) { const auto r = lossless::tileRect(i, w, h); builder.add(i, source.bgra.data() + (size_t(r.y) * sw + r.x) * 4, size_t(sw) * 4); }
    return builder.finish();
  };
  const auto expectFrame = [&](const std::vector<uint8_t>& frame, const std::vector<uint8_t>& v, const std::vector<uint16_t>& tiles, const char* reason) {
    std::vector<uint8_t> expected(size_t(sw) * sh * 4);
    video::BilinearUpscaler::ReferenceResample(v.data(), size_t(vw) * 4, vw, vh, expected.data(), size_t(sw) * 4, sw, sh, 0, 0, sw, sh);
    for (const auto i : tiles) { const auto r = lossless::tileRect(i, sw, sh); for (uint32_t y = r.y; y < r.y + r.height; ++y) for (uint32_t x = r.x; x < r.x + r.width; ++x) { const auto* s = &source.bgra[(size_t(y) * sw + x) * 4]; auto* d = &expected[(size_t(y) * sw + x) * 4]; d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255; } }
    require(frame == expected, reason);
  };
  lossless::Compositor c; require(c.Configure(vw, vh, true), "Scaled compositor configuration");
  auto first = payload(sw, sh, 1, 0, {}, {0, 3, 7});
  require(c.Accept(first.data(), first.size()) == lossless::Compositor::Outcome::accepted && c.scaled() && c.width() == sw && c.videoWidth() == vw, "Source-size tiles were not accepted over a smaller video");
  std::vector<uint8_t> frame(size_t(sw) * sh * 4);
  auto v1 = video(); c.ComposeUpscaled(v1.data(), size_t(vw) * 4, frame.data(), size_t(sw) * 4);  // republish of a video-size shown frame
  expectFrame(frame, v1, {0, 3, 7}, "Republished scaled frame is not tiles over the upscaled video");
  auto drop = payload(sw, sh, 2, 2000, {3}, {});
  require(c.Accept(drop.data(), drop.size()) == lossless::Compositor::Outcome::accepted, "Drop rejected");
  auto v2 = video(); c.ComposeDecodedScaled(v2.data(), size_t(vw) * 4, frame.data(), size_t(sw) * 4, 1999);
  expectFrame(frame, v2, {0, 3, 7}, "Scaled drop applied before its video frame");
  auto v3 = video(); c.ComposeDecodedScaled(v3.data(), size_t(vw) * 4, frame.data(), size_t(sw) * 4, 2000);
  expectFrame(frame, v3, {0, 7}, "A stale scaled tile overlaid newer video");
  auto add = payload(sw, sh, 3, 0, {}, {5});
  require(c.Accept(add.data(), add.size()) == lossless::Compositor::Outcome::accepted && c.republishPending(), "Scaled add not pending");
  c.ComposeAdded(frame.data(), size_t(sw) * 4); expectFrame(frame, v3, {0, 5, 7}, "Scaled add was not republished over the shown frame");
  auto wrong = payload(sw - 2, sh, 4, 0, {}, {1});
  require(c.Accept(wrong.data(), wrong.size()) == lossless::Compositor::Outcome::ignored && c.poisoned(), "Changed source size was accepted");
  auto v4 = video(); c.ComposeDecodedScaled(v4.data(), size_t(vw) * 4, frame.data(), size_t(sw) * 4, 3000);
  expectFrame(frame, v4, {}, "A poisoned scaled compositor composited a tile");
  // Sizes it must refuse: smaller than the video, an invalid frame layout
  // (odd width; the old 4x magnification limit was replaced by wire/stride/
  // memory checks, see Compositor::parse), or any scaling for tracks.
  for (const auto& [w, h, allow] : {std::tuple<uint32_t, uint32_t, bool>{300, 170, true}, {481, 270, true}, {sw, sh, false}}) {
    lossless::Compositor other; require(other.Configure(vw, vh, allow), "Compositor configuration");
    lossless::PayloadBuilder builder(w, h, 1, 0, {}); auto bytes = builder.finish();
    require(other.Accept(bytes.data(), bytes.size()) == lossless::Compositor::Outcome::ignored && !other.scaled(), "An invalid source size was accepted");
  }
  // Scale 1 through the scaled-capable path stays in place (no upscaling).
  lossless::Compositor same; require(same.Configure(sw, sh, true), "Compositor configuration");
  auto unscaled = payload(sw, sh, 1, 0, {}, {2});
  require(same.Accept(unscaled.data(), unscaled.size()) == lossless::Compositor::Outcome::accepted && !same.scaled(), "Unscaled tiles took the scaled path");
}

// A settled tile that is not sent yet changes invisibly to NV12 (no video, no
// content-change tick) exactly when an add packet is built: the host must send
// the CURRENT pixels, not its older mirror.
void candidateVerification() {
  Loop loop(960, 540, deterministic()); std::mt19937 random(21);
  for (auto& b : loop.canvas.bgra) b = uint8_t(random());
  const auto corner = [&](uint32_t i) { const auto r = lossless::tileRect(i, 960, 540); return &loop.canvas.bgra[(size_t(r.y) * 960 + r.x) * 4]; };
  for (uint32_t i = 0; i < loop.source.tileCount(); ++i) { const auto r = lossless::tileRect(i, 960, 540); loop.canvas.fill(int(r.x), int(r.y), int(r.x) + 2, int(r.y) + 2, 255, 255, 255); }
  int guard = 0;
  while (loop.packets == 0 && guard++ < 200) loop.tick();
  require(loop.packets == 1 && loop.source.presentTiles() < loop.source.tileCount(), "Fixture needs a partially sent frame");
  loop.tick(); loop.tick();  // the next add packet is due on the third tick
  const auto before = loop.nv12(); uint32_t changed = 0, unsent = 0;
  for (uint32_t i = 0; i < loop.source.tileCount(); ++i) if (!loop.source.present(i) && unsent++ % 2 == 0) { corner(i)[0] = 254; ++changed; }
  require(changed && before == loop.nv12(), "Fixture change was visible in NV12");
  const auto packets = loop.packets; loop.tick();
  require(loop.packets == packets + 1, "Fixture missed the add tick");
  // A visible change in a sent tile makes the client decode a frame now.
  const uint32_t sent = [&] { for (uint32_t i = 0; i < loop.source.tileCount(); ++i) if (loop.source.present(i)) return i; return 0u; }();
  corner(sent)[1] = uint8_t(corner(sent)[1] ^ 0x80);
  loop.tick();
  loop.until(600);
  require(exact(loop.client, loop.canvas), "Verified candidates did not settle to exact");
}

void budgetsAndMotion() {
  // Continuous motion: tiles of the moving band are never sent while it moves,
  // so submissions equal a plain policy and packets stay drop-only/rare.
  auto settings = deterministic();
  Loop loop(1280, 720, settings); loop.canvas.texture(3);
  host::FrameEncodePolicy plain(size_t(1280) * 720 * 3 / 2); uint64_t plainSubmits = 0, plainNow = 0;
  const auto plainTick = [&](const Loop& l) { plainNow += 16667; const auto d = plain.prepare(l.nv12(), plainNow); if (d.submit) { (void)plain.output(plainNow, !plain.hasUsableIdr(), plainNow, 100); ++plainSubmits; } };
  for (int n = 0; n < 400 && !exact(loop.client, loop.canvas); ++n) { loop.tick(); plainTick(loop); }
  require(exact(loop.client, loop.canvas), "Initial frame was not exact before motion");
  const auto videos0 = loop.videos, plain0 = plainSubmits, packets0 = loop.packets;
  for (int n = 0; n < 120; ++n) {  // a 200 px band scrolling every tick
    for (int y = 300; y < 500; ++y) for (int x = 0; x < 1280; ++x) { auto* p = &loop.canvas.bgra[(size_t(y) * 1280 + x) * 4]; p[0] = uint8_t(x + n * 9); p[1] = uint8_t(y * 2 + n); p[2] = uint8_t((x ^ y) + n * 3); }
    loop.tick(); plainTick(loop);
  }
  require(loop.videos - videos0 == plainSubmits - plain0, "Motion changed the number of video submissions");
  require(loop.packets - packets0 <= 2, "Motion produced more than the initial drop packet(s)");
  loop.until(400);
  require(exact(loop.client, loop.canvas), "Moved band did not settle to exact");
  require(loop.maxPacket <= settings.packetBytes, "A packet exceeded the configured packet bound");
  // Byte rate: noise needs many packets; bytes stay inside the token bucket
  // (plus at most one tile of overshoot) and packets at <= 20 per second.
  Loop heavy(960, 540, settings); std::mt19937 random(9);
  for (auto& b : heavy.canvas.bgra) b = uint8_t(random());
  int ticks = 0; while (!exact(heavy.client, heavy.canvas) && ticks < 1200) { heavy.tick(); ++ticks; }
  require(exact(heavy.client, heavy.canvas), "Noise frame never became exact");
  const double seconds = ticks * 16667 / 1e6;
  require(double(heavy.tileBytes) <= double(settings.burstBytes) + double(settings.rateBytesPerSecond) * seconds + double(lossless::maximumTileBytes + 64), "Tile bytes exceeded the token bucket");
  require(heavy.packets <= uint64_t(seconds * 20) + 2, "Add packets exceeded 20 per second");
}

// office-rate-v1 (tile_link_budget.hpp): at an automatic rate a packet is a tenth of a second of the target at most and
// the bucket a quarter, so that one settled page does not fill the UDP sender's queue by itself (0.31 s of the target).
void packetsFollowTheTarget() {
  constexpr size_t most = 256 * 1024;
  require(host::tilePacketLimit(2650000 / 8, most) == 33125 && host::tileBucketLimit(2650000 / 8, most) == 82812, "The budget at the floor of the rate");
  require(host::tilePacketLimit(0, most) == 32 * 1024 && host::tileBucketLimit(0, most) == 64 * 1024, "The least budget");
  require(host::tilePacketLimit(21000000 / 8, most) == most && host::tileBucketLimit(21000000 / 8, most) == most, "From 21 Mbps on the budget is what it always was");
  require(host::tilePacketLimit(1, 20000) == 20000, "Settings with smaller packets keep them");
  size_t link = 2650000 / 8;
  auto settings = host::LosslessSettings::forTargetRate([&] { return link; }); settings.tickBudgetMs = 0; settings.minimumRateBytesPerSecond = 62500;
  const auto noise = [](Loop& loop) { std::mt19937 random(9); for (auto& b : loop.canvas.bgra) b = uint8_t(random()); };
  const auto settle = [](Loop& loop) { int ticks = 0; while (!exact(loop.client, loop.canvas) && ticks < 4000) { loop.tick(); ++ticks; } require(exact(loop.client, loop.canvas), "A page of noise never became exact"); return ticks; };
  { Loop before(960, 540, settings); noise(before); settle(before); require(before.maxPacket > 200000, "Fixture: without the link's rate a packet fills 256 KB"); }
  settings.linkBytesPerSecond = [&] { return link; };
  Loop loop(960, 540, settings); noise(loop); const int ticks = settle(loop);
  require(loop.maxPacket <= 33125, "A tile packet is more than a tenth of a second of the target");
  require(double(loop.tileBytes) <= 82812 + double(link) * ticks * 16667 / 1e6 + double(lossless::maximumTileBytes + 64), "Tile bytes exceeded the token bucket of a narrow target");
  // The rate rose: the next page goes out in the large packets again.
  link = 40000000 / 8; loop.maxPacket = 0; loop.until(60); for (auto& b : loop.canvas.bgra) b = uint8_t(b * 5 + 1); settle(loop);
  require(loop.maxPacket > 200000, "A raised target kept the narrow one's packets");
}

// Tiles stop under a running client decoder (Agent::stream): 게임 마우스 holds
// the mouse, or the capture was rebuilt for another mode (capture_follow,
// field case: League of Legends left the old desktop's tiles over the
// game until reconnect). The client drops every tile with the next video
// frame, shows none while they are off, and gets them back exactly when they
// resume on the same decoder.
void retirement() {
  for (const bool follow : {false, true}) {
    Loop loop(640, 360, deterministic()); loop.canvas.texture(1);
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Static frame did not become lossless before the pause");
    const auto videos = loop.videos, packets = loop.packets;
    // A follow also requests an IDR for its first tick (force).
    loop.streamTick(false, follow);
    // A game moves where the tiles were: never under an old tile.
    for (int n = 0; n < 30; ++n) { loop.canvas.texture(100 + n); loop.streamTick(false); }
    require(loop.packets == packets + 1 && loop.videos >= videos + 31, "Retirement was not one packet with a video frame, then plain video");
    const auto& p = loop.lastPayload;
    require(lossless::read16(p.data() + 20) == loop.source.tileCount() && lossless::read16(p.data() + 22) == 0 && lossless::read64(p.data() + 12) == loop.now - 30 * 16667, "Retirement did not drop every tile with its own video frame");
    require(loop.client.compositor.presentTiles() == 0 && loop.source.presentTiles() == 0 && !loop.client.compositor.poisoned(), "Tiles survived the retirement");
    // A retired source holds no frame-sized buffer (a follow never resumes it).
    require(loop.source.frameBytesHeld() == 0, "A retired tile source kept its mirror and picture");
    // A requested IDR while retired retires again, in sequence.
    loop.streamTick(false, true);
    require(loop.packets == packets + 2 && !loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == 0, "A forced tick while retired did not retire again in sequence");
    // Resumed (게임 마우스 let go) on the same decoder: same sequence, exact again.
    loop.canvas.texture(7); loop.settle(240);
    require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.source.presentTiles() == loop.source.tileCount(), "Tiles did not come back after the pause");
    require(loop.source.frameBytesHeld() >= size_t(640) * 360 * 4, "A resumed tile source did not recreate its mirror");
  }
  {  // The retirement packet is lost (send queue): the forced tick that follows
     // the dropped media makes the client stop compositing tiles at all.
    Loop loop(640, 360, deterministic()); loop.canvas.texture(2);
    loop.settle(240);
    require(exact(loop.client, loop.canvas), "Static frame did not become lossless before the loss");
    loop.streamTick(false, false, false);
    require(loop.client.compositor.presentTiles() == loop.source.tileCount(), "Fixture: the lost packet reached the client");
    loop.streamTick(false, true);
    require(loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == 0, "A retirement after a lost one left tiles on the client");
    for (int n = 0; n < 10; ++n) { loop.canvas.texture(200 + n); loop.streamTick(false); }
  }
}

// tiles-resync-v1, field case 2026-11-20 (one 1920x1080 output over UDP, eight
// unrepaired losses): a tile packet lost in transit poisons the client at the
// next one, its screen is plain video while the Host counts every tile present.
// The client asks again; Agent::stream starts the source over (a new one): its
// packet 1 restarts the client's compositor and the picture becomes exact again.
void restartAfterLoss() {
  Loop loop(640, 360, deterministic()); loop.canvas.texture(3);
  loop.settle(240);
  require(exact(loop.client, loop.canvas), "Static frame did not become lossless before the loss");
  // A change: its drops arrive with its video; one later packet that only adds
  // tiles is lost (a lost drop shows an old tile until the next packet, a cost
  // this does not change).
  unsigned lost = 0;
  loop.lose = [&](const std::vector<uint8_t>& payload) { if (lost || lossless::read16(payload.data() + 20) || !lossless::read16(payload.data() + 22)) return false; ++lost; return true; };
  loop.canvas.texture(4);
  for (int n = 0; n < 240 && !lost; ++n) loop.streamTick(true);
  require(lost == 1, "Fixture: no tile packet was lost");
  loop.lose = nullptr;
  for (int n = 0; n < 240 && !loop.client.compositor.poisoned(); ++n) { loop.canvas.texture(6 + n % 2); loop.streamTick(true); }
  require(loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == 0, "A lost tile packet did not poison the client");
  for (int n = 0; n < 60; ++n) loop.streamTick(true);
  require(!exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Fixture: the poisoned client was exact, or the Host did not count every tile present");
  // The restart (Agent::stream on a changed resync count): a new source and helper.
  std::destroy_at(&loop.source); std::construct_at(&loop.source, 640u, 360u, deterministic());
  std::destroy_at(&loop.helper); std::construct_at(&loop.helper); loop.retired = false;
  loop.settle(240);
  require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 1, "The restarted source did not make the client exact again");
  // It goes on as one source: a change later is exact again, no second restart.
  loop.canvas.texture(5); loop.settle(240);
  require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 1, "The restarted source did not go on");
}

// tiles-keep-v1. Field 2026-12-07 (one 1920x1080 output over UDP, a still screen of text): in
// 34 minutes 17 tile packets were lost for good, and each time the client's whole picture
// went back to plain video and every tile was sent again. A client that takes a packet
// that names the one it follows keeps its tiles: the Host hears with the LOSS which tile
// packet the client took last (lost()), counts the tiles the later ones named absent, and
// its next packet drops only those. The simulated client waits like the real one: until
// the answer no video reaches it and no tile packet but such a one.
uint32_t sequenceOf(const std::vector<uint8_t>& payload) { return lossless::read32(payload.data() + 8); }
bool based(const std::vector<uint8_t>& payload) { return lossless::isBasedTilePayload(payload.data(), payload.size()); }
uint32_t baseOf(const std::vector<uint8_t>& payload) { return lossless::read32(payload.data() + lossless::headerBytes); }
void keepsTilesAfterLoss() {
  const auto still = [](Loop& loop, int seed) { loop.canvas.texture(seed); loop.settle(240); require(exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Static frame did not become lossless before the loss"); };
  // A small change: its packet (the drops, and the same tiles back at once) is lost, and the client waits from there.
  const auto loseChange = [](Loop& loop) {
    loop.waiting = true; const auto packets = loop.packets;
    loop.canvas.fill(70, 70, 200, 130, 10, 200, 30); loop.streamTick(true);
    require(loop.packets == packets + 1 && !based(loop.lastPayload) && lossless::read16(loop.lastPayload.data() + 20) > 0, "Fixture: the change sent no plain packet with drops");
    return sequenceOf(loop.lastPayload);
  };
  // After a change of the whole picture (dropped with its video, which arrived): the first packet that adds tiles back is lost.
  const auto loseNextAdds = [](Loop& loop) {
    uint32_t from = 0;
    loop.lose = [&](const std::vector<uint8_t>& payload) { if (from || !lossless::read16(payload.data() + 22)) return false; from = sequenceOf(payload); return true; };
    for (int n = 0; n < 240 && !from; ++n) loop.streamTick(true);
    require(from != 0, "Fixture: no tile packet was lost");
    loop.lose = nullptr; loop.waiting = true;
    return from;
  };
  {  scenario = 1;  // A still screen: the packet of a small change is lost, something else changes while the client waits.
    Loop loop(640, 360, deterministic()); still(loop, 3);
    const uint32_t from = loseChange(loop);
    loop.canvas.fill(300, 200, 420, 260, 200, 10, 30);
    for (int n = 0; n < 4; ++n) loop.streamTick(true);
    require(loop.source.sequence() > from && !loop.client.compositor.poisoned(), "Fixture: nothing was sent while the client waited");
    const auto before = loop.source.stats();
    // The LOSS arrives; the tick that answers it sends the packet and its video.
    loop.source.lost(from); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == from - 1 && sequenceOf(loop.lastPayload) == loop.source.sequence(), "The answer to a LOSS did not name the packet it follows");
    require(!loop.client.compositor.poisoned() && loop.client.compositor.stats().rebases == 1 && loop.client.compositor.stats().restarts == 0, "The client did not take the packet that followed an older one");
    require(loop.client.compositor.presentTiles() == loop.source.presentTiles() && loop.source.presentTiles() >= loop.source.tileCount() - 12, "The tiles no lost packet touched did not stay");
    loop.settle(240);
    const auto after = loop.source.stats();
    require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.source.presentTiles() == loop.source.tileCount() && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact again after the loss");
    require(after.rebases == before.rebases + 1 && after.forgets == before.forgets && after.addedTiles - before.addedTiles <= 12 && after.lostTiles - before.lostTiles <= 12, "More tiles were sent again than the lost packets touched");
    // It goes on as before: plain packets, one after the other.
    loop.canvas.fill(10, 10, 60, 60, 1, 2, 3); loop.settle(240);
    require(exact(loop.client, loop.canvas) && !based(loop.lastPayload) && loop.client.compositor.stats().rebases == 1 && !loop.client.compositor.poisoned(), "The source did not go on with plain packets");
    // A LOSS that names no tile packet (a video frame was lost, every tile packet arrived) changes nothing.
    const auto packets = loop.packets; const auto quiet = loop.source.stats();
    loop.source.lost(loop.source.sequence() + 1); loop.answer();
    require(loop.packets == packets && loop.source.stats().rebases == quiet.rebases && loop.source.presentTiles() == loop.source.tileCount() && exact(loop.client, loop.canvas), "A LOSS without a lost tile packet cost tiles");
  }
  {  scenario = 2;  // The answer's packet is lost as well: the next LOSS names the same packet, and its answer follows the same one.
    Loop loop(640, 360, deterministic()); still(loop, 4);
    const uint32_t from = loseChange(loop);
    loop.source.lost(from); loop.streamTick(true, true, false);
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == from - 1, "Fixture: the first answer did not follow the lost packet's predecessor");
    loop.canvas.fill(300, 200, 420, 260, 200, 10, 30); loop.streamTick(true);
    loop.source.lost(from); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == from - 1 && !loop.client.compositor.poisoned() && loop.client.compositor.stats().rebases == 1, "A second answer did not reach back to what the client holds");
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.client.compositor.stats().restarts == 0 && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact after two answers");
  }
  {  scenario = 3;  // The client took more than the Host heard (the LOSS named an older packet): what it took since is dropped and comes back.
    Loop loop(640, 360, deterministic()); still(loop, 5);
    const uint32_t held = loop.source.sequence();
    loop.canvas.fill(70, 70, 200, 130, 10, 200, 30); loop.settle(240);
    require(loop.source.sequence() >= held + 1 && exact(loop.client, loop.canvas), "Fixture: the change was not sent");
    loop.source.lost(held + 1); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == held && !loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == loop.source.presentTiles(), "A client ahead of the named packet did not take the answer");
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact for a client ahead of the named packet");
  }
  {  scenario = 4;  // A scrolling pane (tiles-v2): the packet of a move is lost, the pane scrolls on while the client waits.
    auto settings = deterministic(); settings.moves = true;
    ScrollScene scene; Loop loop(1280, 720, settings);
    int offset = 4000; const int thumb = 100;
    scene.paint(loop.canvas, offset, thumb); loop.settle(400);
    require(exact(loop.client, loop.canvas), "The page was not exact before the scroll");
    for (int n = 0; n < 30; ++n) loop.streamTick(true);
    for (const int dy : {3, 7, 12}) { offset += dy; scene.paint(loop.canvas, offset, thumb); loop.streamTick(true); }
    require(loop.source.stats().moves == 3 && exact(loop.client, loop.canvas), "Fixture: the scroll was not sent as moves");
    const uint32_t from = loop.source.sequence() + 1;
    loop.waiting = true;
    for (const int dy : {9, 5, 14, 6}) { offset += dy; scene.paint(loop.canvas, offset, thumb); loop.streamTick(true); }
    require(loop.source.stats().moves == 7 && loop.source.sequence() >= from + 3, "Fixture: the pane did not scroll on while the client waited");
    offset += 4; scene.paint(loop.canvas, offset, thumb);
    loop.source.lost(from); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == from - 1 && !loop.client.compositor.poisoned() && loop.client.compositor.stats().rebases == 1, "The answer after lost moves was not taken");
    require(loop.client.compositor.presentTiles() == loop.source.presentTiles() && loop.source.presentTiles() > 0, "Client and Host disagree about the tiles after lost moves");
    for (const int dy : {2, 2, 2}) { offset += dy; scene.paint(loop.canvas, offset, thumb); loop.streamTick(true); }
    loop.settle(400);
    requireExact(loop, host::LosslessTileSource::Stats{}, "The page did not become exact after lost moves");
    require(!loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 0 && loop.client.compositor.presentTiles() == loop.source.presentTiles(), "The client stopped compositing after lost moves");
  }
  {  scenario = 5;  // The answer's packet never comes but its video does: the next plain packet shows the gap, the
     // client asks for a restart (tiles-resync-v1), and the new source counts on from the old one.
    Loop loop(640, 360, deterministic()); still(loop, 6);
    loop.canvas.texture(60); loop.streamTick(true);
    const uint32_t from = loseNextAdds(loop);
    loop.source.lost(from); loop.answer(true, false);
    for (int n = 0; n < 240 && !loop.client.compositor.poisoned(); ++n) loop.streamTick(true);
    require(loop.client.compositor.poisoned(), "A lost answer packet did not show as a gap");
    const uint32_t after = loop.source.sequence();
    std::destroy_at(&loop.source); std::construct_at(&loop.source, 640u, 360u, deterministic(), 0u, 0u, after);
    std::destroy_at(&loop.helper); std::construct_at(&loop.helper); loop.retired = false;
    // Its first packet goes at once and stands on nothing, whatever it holds.
    const auto packets = loop.packets; loop.streamTick(true);
    require(loop.packets == packets + 1 && based(loop.lastPayload) && baseOf(loop.lastPayload) == 0 && sequenceOf(loop.lastPayload) == after + 1, "A source that counts on did not open with a packet that stands on nothing");
    require(!loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 1 && loop.client.compositor.presentTiles() == 0, "The client did not start over on that packet");
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.client.compositor.stats().restarts == 1 && loop.source.stats().forgets == 1, "The source that counts on did not make the client exact");
    // That opening packet is lost too: nothing the client holds is known, so the next one stands on nothing again.
    const uint32_t again = loop.source.sequence();
    std::destroy_at(&loop.source); std::construct_at(&loop.source, 640u, 360u, deterministic(), 0u, 0u, again);
    std::destroy_at(&loop.helper); std::construct_at(&loop.helper);
    loop.waiting = true; loop.streamTick(true, false, false);
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == 0 && loop.client.compositor.presentTiles() == loop.source.tileCount(), "Fixture: the lost opening packet reached the client");
    for (int n = 0; n < 20; ++n) loop.streamTick(true);
    loop.source.lost(again + 1); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == 0 && !loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 2, "A lost opening packet was not said again");
    require(loop.client.compositor.presentTiles() == loop.source.presentTiles(), "Client and Host disagree after the opening packet was said again");
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact after a lost opening packet");
  }
  {  scenario = 6;  // The packet that retires the tiles (a paused or followed source) is lost: the forced tick that answers says it to a client on any packet.
    Loop loop(640, 360, deterministic()); still(loop, 7);
    loop.waiting = true; loop.streamTick(false);
    const uint32_t from = loop.source.sequence();
    require(loop.client.compositor.presentTiles() == loop.source.tileCount(), "Fixture: the lost retirement reached the client");
    loop.source.lost(from); loop.answer(false);
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == 0 && !loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == 0, "A lost retirement left tiles on the client or stopped its compositor");
    for (int n = 0; n < 10; ++n) { loop.canvas.texture(200 + n); loop.streamTick(false); }
    loop.canvas.texture(8); loop.settle(240);
    require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == loop.source.tileCount(), "Tiles did not come back after a lost retirement");
  }
  {  scenario = 7;  // The very first packet of a stream is lost: the same, for a source that counts from 1.
    Loop loop(640, 360, deterministic()); loop.canvas.texture(9);
    loop.waiting = true;
    for (int n = 0; n < 240 && !loop.source.sequence(); ++n) loop.streamTick(true);
    require(loop.source.sequence() == 1 && !based(loop.lastPayload), "Fixture: the first packet was not a plain packet 1");
    loop.source.lost(1); loop.answer();
    require(based(loop.lastPayload) && baseOf(loop.lastPayload) == 0 && !loop.client.compositor.poisoned(), "A lost first packet was not followed by one that stands on nothing");
    loop.settle(240);
    require(exact(loop.client, loop.canvas) && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact after a lost first packet");
  }
  {  scenario = 8;  // A video frame is lost and no tile packet, but the picture changes on the tick that answers: that tick's own
     // packet names what it follows, or it would never arrive (the client still waits) and its gap would cost every tile.
    Loop loop(640, 360, deterministic()); still(loop, 10);
    const uint32_t held = loop.source.sequence();
    loop.waiting = true; loop.streamTick(true);
    require(loop.source.sequence() == held, "Fixture: a still picture sent a tile packet");
    loop.canvas.fill(70, 70, 200, 130, 10, 200, 30);
    loop.source.lost(held + 1); loop.answer();
    require(sequenceOf(loop.lastPayload) == held + 1 && based(loop.lastPayload) && baseOf(loop.lastPayload) == held, "The packet of the tick that answers a LOSS did not name what it follows");
    require(!loop.client.compositor.poisoned() && loop.client.compositor.presentTiles() == loop.source.presentTiles() && loop.client.compositor.stats().rebases == 0 && loop.source.stats().rebases == 0 && loop.source.stats().lostTiles == 0, "A LOSS without a lost tile packet was counted as one, or its tick's packet was not taken");
    // The next packets are plain again.
    loop.canvas.fill(300, 200, 420, 260, 200, 10, 30); loop.settle(240);
    require(exact(loop.client, loop.canvas) && !based(loop.lastPayload) && !loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 0 && loop.client.compositor.presentTiles() == loop.source.tileCount(), "The picture did not become exact after a LOSS without a lost tile packet");
    // A LOSS on a still picture leaves no mark on a later tick's packet.
    loop.source.lost(loop.source.sequence() + 1); loop.answer();
    loop.canvas.fill(10, 10, 60, 60, 1, 2, 3); loop.streamTick(true);
    require(!based(loop.lastPayload) && !loop.client.compositor.poisoned(), "A LOSS marked the packet of a later tick");
  }
  {  scenario = 9;  // The same while the tiles rest: the answer's forced tick retires them again, and that packet names what it follows.
    Loop loop(640, 360, deterministic()); still(loop, 11);
    loop.streamTick(false);
    const uint32_t held = loop.source.sequence();
    require(loop.client.compositor.presentTiles() == 0 && !based(loop.lastPayload), "Fixture: the retirement did not reach the client as a plain packet");
    loop.source.lost(held + 1); loop.answer(false);
    require(sequenceOf(loop.lastPayload) == held + 1 && based(loop.lastPayload) && baseOf(loop.lastPayload) == held && !loop.client.compositor.poisoned(), "A retirement said again with the answer did not name what it follows");
    loop.canvas.texture(12); loop.settle(240);
    require(exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned() && loop.client.compositor.stats().restarts == 0 && loop.client.compositor.presentTiles() == loop.source.tileCount(), "Tiles did not come back after a LOSS while they rested");
  }
}
// The compositor's rules for a packet that names the one it follows (TSL2).
// tiles-keep-v1, what one lost tile packet costs (synthetic pixels, a still 1920x1080 picture, the
// packet of one small change lost, four ticks until the Host hears): tiles and tile bytes sent
// again, tiles the client shows as plain video right after the answer, and ticks until its
// picture is exact again. `restart` is a client that does not keep: the next packet poisons it
// and it asks for a new source (the time until its statistics show that is not in its ticks). Printed
// with the unit result; beyond "keeping costs a tenth" the numbers are no pass rule.
std::string lossCostSummary;
void lossCost() {
  struct Cost { uint64_t tiles = 0, bytes = 0; int ticks = 0; uint32_t plainTiles = 0; };
  const auto lose = [](Loop& loop) {
    loop.canvas.texture(3); loop.settle(2000);
    require(exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Fixture: the still picture did not become lossless");
    loop.waiting = true; loop.canvas.fill(70, 70, 200, 130, 10, 200, 30); loop.streamTick(true);
    const uint32_t from = sequenceOf(loop.lastPayload);
    for (int n = 0; n < 4; ++n) loop.streamTick(true);
    return from;
  };
  const auto untilExact = [](Loop& loop, Cost& cost) { while (cost.ticks < 2000 && !exact(loop.client, loop.canvas)) { loop.streamTick(true); ++cost.ticks; } require(exact(loop.client, loop.canvas), "The picture did not become exact again"); };
  Cost keep, restart;
  {  scenario = 101;
    Loop loop(1920, 1080, deterministic()); const uint32_t from = lose(loop);
    const auto before = loop.source.stats();
    loop.source.lost(from); loop.answer(); ++keep.ticks;
    keep.plainTiles = loop.source.tileCount() - loop.client.compositor.presentTiles();
    untilExact(loop, keep);
    keep.tiles = loop.source.stats().addedTiles - before.addedTiles; keep.bytes = loop.source.stats().payloadBytes - before.payloadBytes;
    require(loop.client.compositor.stats().restarts == 0 && loop.client.compositor.stats().rebases == 1, "The client that keeps was restarted");
  }
  {
    scenario = 102; Loop loop(1920, 1080, deterministic()); lose(loop);
    // The answer's video ends the wait; the lost packet's tiles are stale on this client until the next tile packet shows the gap.
    loop.staleExpected = true; loop.answer();
    require(!exact(loop.client, loop.canvas) && !loop.client.compositor.poisoned(), "Fixture: the client that does not keep showed no stale tile");
    loop.canvas.fill(300, 200, 420, 260, 200, 10, 30);
    for (int n = 0; n < 240 && !loop.client.compositor.poisoned(); ++n) loop.streamTick(true);
    require(loop.client.compositor.poisoned(), "Fixture: the client that does not keep was not poisoned");
    loop.staleExpected = false;
    restart.plainTiles = loop.source.tileCount() - loop.client.compositor.presentTiles();
    std::destroy_at(&loop.source); std::construct_at(&loop.source, 1920u, 1080u, deterministic());
    std::destroy_at(&loop.helper); std::construct_at(&loop.helper); loop.retired = false;
    untilExact(loop, restart);
    restart.tiles = loop.source.stats().addedTiles; restart.bytes = loop.source.stats().payloadBytes;
    require(loop.client.compositor.stats().restarts == 1, "The client that does not keep was not restarted once");
  }
  require(keep.tiles * 10 < restart.tiles && keep.bytes * 10 < restart.bytes && keep.plainTiles * 10 < restart.plainTiles, "Keeping the tiles through a loss did not cost a tenth of a restart");
  const auto text = [](const Cost& c) { return "{\"tilesSentAgain\":" + std::to_string(c.tiles) + ",\"tileBytes\":" + std::to_string(c.bytes) + ",\"ticksUntilExact\":" + std::to_string(c.ticks) + ",\"tilesPlainAfterLoss\":" + std::to_string(c.plainTiles) + "}"; };
  scenario = 0;
  lossCostSummary = ",\"lossCost1920x1080\":{\"keep\":" + text(keep) + ",\"restart\":" + text(restart) + "}";
}

void basedPacketRules() {
  const int w = 256, h = 128; Canvas a(w, h), b(w, h); a.texture(1); b.texture(2);
  const auto payload = [&](uint32_t sequence, const uint32_t* base, uint64_t dropPts, std::vector<uint16_t> drops, const Canvas& source, std::vector<uint16_t> adds) {
    lossless::PayloadBuilder builder(w, h, sequence, dropPts, drops, base);
    for (const auto i : adds) { const auto r = lossless::tileRect(i, w, h); builder.add(i, source.bgra.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4); }
    return builder.finish();
  };
  const auto tileOf = [&](const std::vector<uint8_t>& rgba, const Canvas& source, uint16_t i) { const auto r = lossless::tileRect(i, w, h); return sameRgb(source.bgra.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4, rgba.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4, r.width, r.height); };
  const auto ignored = [](Client& c, const std::vector<uint8_t>& packet) { return c.compositor.Accept(packet.data(), packet.size()) == lossless::Compositor::Outcome::ignored; };
  {  // The layout: the same header, then the base, then the drops.
    const uint32_t base = 7; const auto p = payload(9, &base, 123, {4, 5}, a, {});
    require(p.size() == lossless::basedHeaderBytes + 4 && p[3] == '2' && lossless::isTilePayload(p.data(), p.size()) && lossless::isBasedTilePayload(p.data(), p.size()) && lossless::read32(p.data() + 8) == 9 &&
            lossless::read32(p.data() + lossless::headerBytes) == 7 && lossless::read16(p.data() + 20) == 2 && lossless::read16(p.data() + lossless::basedHeaderBytes) == 4 && lossless::read16(p.data() + lossless::basedHeaderBytes + 2) == 5, "A based packet's layout");
    const auto plain = payload(9, nullptr, 123, {4, 5}, a, {});
    require(plain.size() == lossless::headerBytes + 4 && plain[3] == '1' && !lossless::isBasedTilePayload(plain.data(), plain.size()), "A plain packet's layout changed");
  }
  {  // It is the next packet for a client anywhere from its base on.
    Client c(w, h); c.decoded(Client::video(a), 1000);
    c.tile(payload(1, nullptr, 0, {}, a, {0, 1, 2}));
    c.tile(payload(2, nullptr, 0, {}, a, {3}));
    uint32_t base = 2;
    c.tile(payload(5, &base, 2000, {1}, a, {6}));  // 3 and 4 were lost; whatever they touched is in its drops
    require(c.compositor.stats().rebases == 1 && c.compositor.stats().restarts == 0 && c.compositor.presentTiles() == 5 && tileOf(c.published, a, 0) && tileOf(c.published, a, 6), "A packet that follows the client's last one was not taken with the other tiles kept");
    c.decoded(Client::video(b), 2000);
    require(!tileOf(c.published, a, 1) && tileOf(c.published, a, 0) && tileOf(c.published, a, 3) && c.compositor.presentTiles() == 4, "Its drops did not apply with their video frame");
    base = 3; c.tile(payload(7, &base, 0, {}, a, {7}));  // the client is ahead of the base
    require(c.compositor.stats().rebases == 2 && c.compositor.presentTiles() == 5, "A packet with an older base than the client's last one was not taken");
    c.tile(payload(8, nullptr, 0, {}, b, {1}));  // plain packets go on from it
    require(c.compositor.presentTiles() == 6 && !c.compositor.poisoned(), "A plain packet after a based one was not taken");
    base = 8; c.tile(payload(9, &base, 0, {}, a, {}));  // right behind its base: an ordinary next packet, nothing between was lost
    require(c.compositor.stats().packets == 6 && c.compositor.stats().rebases == 2 && !c.compositor.poisoned(), "A based packet right after the client's last one was not taken, or was counted as a loss");
  }
  {  // A base the client does not hold, or a number it already passed: a gap, as before.
    Client c(w, h); c.decoded(Client::video(a), 1);
    c.tile(payload(1, nullptr, 0, {}, a, {0}));
    uint32_t base = 3;
    require(ignored(c, payload(5, &base, 0, {}, a, {1})) && c.compositor.poisoned(), "A packet that follows one the client never took was taken");
    // Poisoned: only a packet that stands on nothing starts it over.
    base = 1; require(ignored(c, payload(6, &base, 0, {}, a, {1})) && c.compositor.poisoned() && c.compositor.stats().rebases == 0, "A poisoned compositor took a based packet");
    base = 0; c.tile(payload(7, &base, 0, {}, b, {2}));
    require(!c.compositor.poisoned() && c.compositor.stats().restarts == 1 && c.compositor.stats().rebases == 0 && c.compositor.presentTiles() == 1 && tileOf(c.published, b, 2), "A packet that stands on nothing did not start the compositor over");
    // What the old tiles left in the published picture goes with the next video frame.
    c.decoded(Client::video(b), 5);
    require(tileOf(c.published, b, 2) && !tileOf(c.published, a, 0), "A tile of before the restart overlaid the next video frame");
    c.tile(payload(8, nullptr, 0, {}, b, {3}));
    require(c.compositor.presentTiles() == 2, "The source did not go on after it");
    Client d(w, h); d.decoded(Client::video(a), 1);
    d.tile(payload(1, nullptr, 0, {}, a, {0})); d.tile(payload(2, nullptr, 0, {}, a, {1}));
    base = 1; require(ignored(d, payload(2, &base, 0, {}, a, {2})) && d.compositor.poisoned(), "A based packet with a number the client passed was taken");
  }
  {  // A new decoder under a source that counts on: its first packet stands on nothing, with any number.
    Client c(w, h); c.decoded(Client::video(a), 1);
    uint32_t base = 0; c.tile(payload(41, &base, 0, {}, a, {0, 1}));
    require(c.compositor.stats().restarts == 0 && c.compositor.presentTiles() == 2 && !c.compositor.poisoned(), "A new compositor did not take a packet that stands on nothing");
    c.tile(payload(42, nullptr, 0, {}, a, {2}));
    require(c.compositor.presentTiles() == 3 && !c.compositor.poisoned(), "Plain packets did not go on from that number");
  }
  {  // Truncated at the base, or at its drops.
    Client c(w, h); c.decoded(Client::video(a), 1);
    uint32_t base = 0; auto cut = payload(1, &base, 0, {}, a, {}); cut.resize(lossless::headerBytes + 2);
    require(ignored(c, cut) && c.compositor.poisoned(), "A based packet cut inside its base was taken");
    Client d(w, h); d.decoded(Client::video(a), 1);
    auto drops = payload(1, &base, 0, {1, 2, 3}, a, {}); drops.resize(drops.size() - 3);
    require(ignored(d, drops) && d.compositor.poisoned(), "A based packet cut inside its drops was taken");
  }
}

// The capture's composed BGRA view stops following the picture the encoder
// gets (field case, League of Legends: 540 of 540 tiles of
// the old desktop stayed present while 32 fps of the game were encoded). The
// picture anchors the tiles: each tile whose part of the picture changes drops
// with that video frame, also when the dirty hint says nothing changed; none is
// added while its BGRA does not convert to the picture; they return when the
// view follows the capture again.
void pictureAnchorsTiles() {
  for (const bool hinted : {false, true}) {
    Loop loop(640, 360, deterministic()); loop.canvas.texture(1);
    loop.until(240);
    require(exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Static frame did not become lossless before the divergence");
    for (int n = 0; n < 10; ++n) loop.tick(std::vector<host::capture::PixelRect>{});
    const Canvas desktop = loop.canvas;
    const auto hint = [&]() -> std::optional<std::vector<host::capture::PixelRect>> { if (hinted) return std::vector<host::capture::PixelRect>{}; return std::nullopt; };
    // The game moves; the view still shows the desktop.
    for (int n = 0; n < 30; ++n) { loop.canvas.texture(100 + n); loop.divergentTick(desktop, hint()); }
    require(loop.source.presentTiles() == 0 && loop.client.compositor.presentTiles() == 0 && !loop.client.compositor.poisoned(), "Desktop tiles stayed over the moving picture");
    // The game holds still for a second: no desktop tile comes back.
    for (int n = 0; n < 60; ++n) loop.divergentTick(desktop, hint());
    require(loop.source.presentTiles() == 0 && loop.client.compositor.presentTiles() == 0, "A tile that is not the encoder's picture was added");
    require(loop.source.stats().mismatchTiles > 0, "The view that is not the picture's source was not counted");
    // The view follows the capture again: exact.
    loop.tick(); loop.until(240);
    require(exact(loop.client, loop.canvas) && loop.source.presentTiles() == loop.source.tileCount(), "Tiles did not return once the view followed the picture");
  }
  {  // A consistent capture never counts a mismatch.
    Loop loop(640, 360, deterministic()); loop.canvas.texture(4); loop.until(240);
    for (int n = 0; n < 20; ++n) { loop.canvas.fill(0, 0, 200, 100, uint8_t(n * 9), 30, 60); loop.tick(); }
    loop.until(240);
    require(exact(loop.client, loop.canvas) && loop.source.stats().mismatchTiles == 0, "A consistent capture counted a mismatch");
  }
}

// The same over a downscaled picture (legacy encoder smaller than the source;
// tiles in source pixels, the capture's AreaScaler). The part of the picture a
// tile alone makes anchors it: motion right next to a tile does not drop it; a
// frozen view neither keeps tiles over a moving picture nor adds them while the
// picture holds still.
void pictureAnchorsScaledTiles() {
  constexpr uint32_t sw = 640, sh = 360, pw = 320, ph = 180;
  Canvas picture{int(sw), int(sh)}, view{int(sw), int(sh)}; picture.texture(1);
  host::LosslessTileSource source(sw, sh, deterministic(), pw, ph); host::FrameEncodePolicy policy(size_t(pw) * ph * 3 / 2); host::ParallelWork helper;
  lossless::Compositor client; require(client.Configure(pw, ph, true), "Scaled compositor configuration");
  host::capture::AreaScaler scaler{int(sw), int(sh), int(pw), int(ph)};
  std::vector<uint8_t> reduced(size_t(pw) * ph * 4), nv12(size_t(pw) * ph * 3 / 2), decoded(size_t(pw) * ph * 4, 0), shown(size_t(sw) * sh * 4);
  uint64_t now = 0;
  // follow: the view is the picture's source; else it keeps what it showed.
  const auto tick = [&](bool follow, bool changed) {
    now += 16667; if (follow) view = picture;
    scaler.scale(picture.bgra.data(), size_t(sw) * 4, reduced.data(), size_t(pw) * 4); host::bgraToNv12(reduced.data(), nv12.data(), int(pw), int(ph));
    host::BufferComposedFrame frame(view.bgra.data(), int(sw), int(sh), changed ? std::nullopt : std::optional<std::vector<host::capture::PixelRect>>(std::vector<host::capture::PixelRect>{}));
    bool encoded = false;
    const auto result = host::losslessTick(source, helper, frame, policy, nv12, now, [&] { encoded = true; });
    require(result.decision.submit == encoded, "Encode call does not match the decision");
    if (result.payload) require(client.Accept(result.payload->data(), result.payload->size()) == lossless::Compositor::Outcome::accepted, "Scaled tile packet rejected");
    if (result.decision.submit) {
      require(policy.output(now, !policy.hasUsableIdr(), now, 100), "Synthetic output");
      if (client.active() && client.scaled()) client.ComposeDecodedScaled(decoded.data(), size_t(pw) * 4, shown.data(), size_t(sw) * 4, now);
    }
  };
  const auto settle = [&] { tick(true, true); for (int n = 0; n < 240 && source.presentTiles() < source.tileCount(); ++n) tick(true, false); return source.presentTiles() == source.tileCount(); };
  require(settle(), "Scaled static frame did not become lossless");
  // Motion right of x = 320, a tile column edge: columns 0-4 stay lossless.
  for (int n = 0; n < 30; ++n) {
    for (uint32_t y = 0; y < sh; ++y) for (uint32_t x = 320; x < sw; ++x) { auto* p = &picture.bgra[(size_t(y) * sw + x) * 4]; p[0] = uint8_t(x * 3 + n * 7); p[1] = uint8_t(y + n * 11); p[2] = uint8_t((x ^ y) + n); }
    tick(true, true);
    for (uint32_t row = 0; row < lossless::tileRows(sh); ++row) for (uint32_t column = 0; column < 5; ++column) require(source.present(row * lossless::tileColumns(sw) + column), "Motion beside a scaled tile dropped it");
  }
  require(settle(), "Scaled frame did not settle after the motion");
  // The view freezes while the picture moves everywhere, then holds still.
  for (int n = 0; n < 30; ++n) {
    picture.texture(300 + n); tick(false, true);
    require(source.presentTiles() == 0 && client.presentTiles() == 0, "Scaled tiles stayed over the moving picture");
  }
  for (int n = 0; n < 60; ++n) tick(false, true);
  require(source.presentTiles() == 0 && client.presentTiles() == 0 && !client.poisoned(), "A scaled tile was added from a view that is not the picture's source");
  require(settle(), "Scaled tiles did not return once the view followed the picture");
}

void compositorRules() {
  const int w = 256, h = 128; Canvas a(w, h), b(w, h); a.texture(1); b.texture(2);
  const auto payload = [&](uint32_t sequence, uint64_t dropPts, std::vector<uint16_t> drops, const Canvas& source, std::vector<uint16_t> adds) {
    lossless::PayloadBuilder builder(w, h, sequence, dropPts, drops);
    for (const auto i : adds) { const auto r = lossless::tileRect(i, w, h); builder.add(i, source.bgra.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4); }
    return builder.finish();
  };
  const auto tileOf = [&](const std::vector<uint8_t>& rgba, const Canvas& source, uint16_t i) { const auto r = lossless::tileRect(i, w, h); return sameRgb(source.bgra.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4, rgba.data() + (size_t(r.y) * w + r.x) * 4, size_t(w) * 4, r.width, r.height); };
  {  // A stale tile never overlays newer video: drop applies at pts >= dropPts.
    Client c(w, h); c.decoded(Client::video(a), 1000);
    c.tile(payload(1, 0, {}, a, {0, 1, 5}));
    require(c.republishes == 1 && tileOf(c.published, a, 0) && tileOf(c.published, a, 5), "Added tiles were not republished");
    c.tile(payload(2, 3000, {0}, a, {}));
    c.decoded(Client::video(a), 2000);  // a video frame older than the change
    require(tileOf(c.published, a, 0), "Drop applied before its video frame");
    c.decoded(Client::video(b), 3000);
    require(!tileOf(c.published, a, 0) && !tileOf(c.published, b, 0) && tileOf(c.published, a, 1), "Dropped tile still overlays the newer video");
    c.decoded(Client::video(b), 4000);
    require(!tileOf(c.published, a, 0) && c.compositor.presentTiles() == 2, "Dropped tile came back");
    // An add newer than a pending drop replaces it.
    c.tile(payload(3, 9000, {1}, a, {}));
    c.tile(payload(4, 0, {}, b, {1}));
    c.decoded(Client::video(b), 9000);
    require(tileOf(c.published, b, 1), "Newer add lost to an older pending drop");
  }
  {  // Epoch/resize: a fresh compositor has nothing; a size mismatch is ignored and poisons.
    Client c(w, h); c.decoded(Client::video(a), 1);
    c.tile(payload(1, 0, {}, a, {2}));
    require(c.compositor.Configure(w, h) && c.compositor.presentTiles() == 0 && !c.compositor.active(), "Reconfiguration kept tiles");
    lossless::PayloadBuilder other(w + 2, h, 1, 0, {}); auto wrong = other.finish();
    require(c.compositor.Accept(wrong.data(), wrong.size()) == lossless::Compositor::Outcome::ignored && c.compositor.poisoned(), "Wrong-size tile packet was accepted");
    c.decoded(Client::video(a), 2);
    require(!tileOf(c.published, a, 2), "A poisoned compositor composited a tile");
  }
  {  // Lost burst (sequence gap) and partial packets are harmless: no tile is shown again.
    Client c(w, h); c.decoded(Client::video(a), 1);
    c.tile(payload(1, 0, {}, a, {3, 4}));
    auto lost = payload(3, 0, {}, a, {6});
    require(c.compositor.Accept(lost.data(), lost.size()) == lossless::Compositor::Outcome::ignored && c.compositor.poisoned(), "Sequence gap not detected");
    c.decoded(Client::video(b), 2);
    require(!tileOf(c.published, a, 3) && !tileOf(c.published, a, 6) && c.compositor.presentTiles() == 0, "Tiles survived a lost burst");
    Client d(w, h); d.decoded(Client::video(a), 1);
    auto partial = payload(1, 0, {}, a, {3, 4}); partial.resize(partial.size() - 5);
    require(d.compositor.Accept(partial.data(), partial.size()) == lossless::Compositor::Outcome::ignored && d.compositor.poisoned(), "Truncated burst accepted");
    d.decoded(Client::video(a), 2);
    require(!tileOf(d.published, a, 3), "Truncated burst composited a tile");
    // H.264 payloads are never claimed.
    const uint8_t annexB[] = {0, 0, 0, 1, 0x65, 1, 2};
    require(d.compositor.Accept(annexB, sizeof(annexB)) == lossless::Compositor::Outcome::notTile, "H.264 payload claimed as a tile packet");
  }
  {  // Drops for absent tiles and out-of-range indices.
    Client c(w, h); c.decoded(Client::video(a), 1);
    c.tile(payload(1, 5, {7}, a, {}));  // absent: no effect
    auto bad = payload(2, 5, {9999}, a, {});
    require(c.compositor.Accept(bad.data(), bad.size()) == lossless::Compositor::Outcome::ignored && c.compositor.poisoned(), "Out-of-range drop accepted");
  }
}
// A manual probe, not part of the fixture run: `--screen <ticks> [moves]` feeds
// what is on the real primary screen through the same loop (source, policy,
// compositor and every invariant of Loop::tick), one tick per 1/60 s. Run it
// while an application scrolls real text to see how many of the ticks on which
// the picture changed were pixel-identical on the client.
int screenProbe(int ticks, bool moves) {
  const int w = GetSystemMetrics(SM_CXSCREEN) & ~1, h = GetSystemMetrics(SM_CYSCREEN) & ~1;
  const HDC screen = GetDC(nullptr); const HDC memory = CreateCompatibleDC(screen);
  BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = w; info.bmiHeader.biHeight = -h; info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr; const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!screen || !memory || !bitmap || !bits) throw std::runtime_error("No screen to read");
  SelectObject(memory, bitmap);
  auto settings = host::LosslessSettings::forBitrate(12000000); settings.moves = moves;
  Loop loop(w, h, settings);
  using Clock = std::chrono::steady_clock;
  uint64_t exactTicks = 0, changing = 0, exactChanging = 0; double worstMs = 0, totalMs = 0;
  for (int n = 0; n < ticks; ++n) {
    const auto began = Clock::now();
    if (!BitBlt(memory, 0, 0, w, h, screen, 0, 0, SRCCOPY)) throw std::runtime_error("The screen could not be read");
    GdiFlush();
    std::memcpy(loop.canvas.bgra.data(), bits, loop.canvas.bgra.size());
    const auto videos = loop.videos; const auto ticking = Clock::now();
    loop.tick();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - ticking).count(); worstMs = std::max(worstMs, ms); totalMs += ms;
    const bool same = exact(loop.client, loop.canvas), changed = loop.videos != videos;
    exactTicks += same ? 1 : 0; changing += changed ? 1 : 0; exactChanging += changed && same ? 1 : 0;
    std::this_thread::sleep_until(began + std::chrono::microseconds(16667));
  }
  const auto& s = loop.source.stats();
  std::cout << "{\"kind\":\"lossless-screen-probe\",\"moves\":" << (moves ? "true" : "false") << ",\"size\":\"" << w << "x" << h << "\",\"ticks\":" << ticks << ",\"exactTicks\":" << exactTicks
            << ",\"changingTicks\":" << changing << ",\"exactWhileChanging\":" << exactChanging << ",\"movesSent\":" << s.moves << ",\"movesNotSent\":" << s.moveRefusals << ",\"moveBytes\":" << s.moveBytes
            << ",\"cameBackTiles\":" << s.growTiles << ",\"addedTiles\":" << s.addedTiles << ",\"droppedTiles\":" << s.droppedTiles << ",\"mismatchTiles\":" << s.mismatchTiles << ",\"tileBytes\":" << loop.tileBytes
            << ",\"moveMs\":" << s.moveMs << ",\"tickMsMean\":" << totalMs / ticks << ",\"tickMsMax\":" << worstMs << ",\"clientMoves\":" << loop.client.compositor.stats().moves
            << ",\"poisoned\":" << (loop.client.compositor.poisoned() ? "true" : "false") << "}\n";
  DeleteObject(bitmap); DeleteDC(memory); ReleaseDC(nullptr, screen);
  return 0;
}
}

int main(int argc, char** argv) {
  try {
    if (argc >= 3 && std::string(argv[1]) == "--screen") return screenProbe(std::atoi(argv[2]), argc >= 4 && std::string(argv[3]) == "moves");
    codecRoundTrip(); compositorRules(); upscalerMatchesReference(); scaledCompositorRules(); tileSourceDiffing(); smallChangesAreExactAtOnce(); holdStopsTilePackets(); largeChangeSettlesWhenStill(); candidateVerification(); budgetsAndMotion(); packetsFollowTheTarget(); retirement(); restartAfterLoss(); basedPacketRules(); keepsTilesAfterLoss(); lossCost();
    scenario = 0; pictureAnchorsTiles(); pictureAnchorsScaledTiles(); scrollingStaysExact(); scrollBeyondStripBudget();
    std::cout << "{\"kind\":\"lossless-tiles-unit\",\"checks\":" << checks << lossCostSummary << ",\"syntheticPixels\":true,\"encoder\":false,\"realSessionAcceptance\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "lossless tiles: " << error.what(); if (scenario) std::cerr << " (case " << scenario << ")"; std::cerr << '\n'; return 1; }
}
