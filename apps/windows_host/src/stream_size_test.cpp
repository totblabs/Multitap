// stream-size-v1 (stream_size.hpp): negotiated decoder limits, full-size
// encoding within them, the measured-load scale controller, the client decoder
// report hand-over and the portrait owned-output rule. Pure logic: no capture,
// encoder, display or network is used.
#include "stream_size.hpp"
#include "stream_resize.hpp"
#include "initial_viewport.hpp"
#include <iostream>

namespace {
using namespace host;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
Json parse(const std::string& text) { return JsonParser::parse(text); }
using Clock = EncodeScaleController::Clock;
const DecoderLimits windows{3840, 3840, 8294400, 0};           // software decoder: no declared rate
const DecoderLimits phone{3840, 3840, 8294400, 248832000};     // 4K30-class hardware decoder
const DecoderLimits fast{3840, 3840, 8294400, 497664000};      // 4K60-class hardware decoder
StreamSizeBounds bounds(int width, int height, const DecoderLimits& limits, int fps = 60, std::optional<uint64_t> cap = {}) {
  return StreamSizeBounds{width, height, fps, 3840, 3840, limits, cap};
}
// A window with continuous motion: `frames` encoded, each `fixed` ms capture
// plus `scalable` ms convert/encode; the thread busy for `busy` of the second.
EncodeHostWindow motion(uint32_t frames, double fixed, double scalable, double busy = 0.99) {
  return {1.0, busy * 1000, fixed * frames, scalable * frames, frames};
}
EncodeHostWindow still() { return {1.0, 20, 0, 0, 0}; }
// Who makes a picture, as the Host does: on a desktop without a GPU always the CPU; with one the GPU, but only a
// picture of the source's own size (a smaller one is read back and shrunk by the CPU there too).
EncodeHostWindow onCpu(EncodeHostWindow window) { window.captured = std::max(window.captured, window.frames); window.cpuFrames = window.frames; return window; }
EncodeHostWindow onGpu(const EncodeScaleController& controller, EncodeHostWindow window) {
  window.captured = std::max(window.captured, window.frames); window.cpuFrames = controller.scalePermille() < 999 ? window.frames : 0; return window;
}

// A desktop without a GPU at 2688x1340 (field 2026-12-19, ms a tick): a program reports the whole screen as drawn
// again 40 times a second and 37 % of those ticks really change it. 25 ms a tick on average at full size, and
// shrinking costs the CPU more than the smaller picture saves: 39 ms at 0.75 and 33 at 0.5 while another program
// wants the same CPU, which happens for twelve seconds of every minute here (`strength` times the cost); for five
// others the screen rests. taken: the loop says which ticks took a new frame. cpu: the rule knows that the CPU makes
// the pictures. Neither is the rule as released.
struct Swing { int sizes = 0, smaller = 0, lowestPermille = 1000; double frames = 0, frozenMs = 0; };
Swing textDesktop(bool taken, bool cpu, double strength, int seconds) {
  const auto start = Clock::now();
  EncodeScaleController c(bounds(2688, 1340, fast), {}, start);
  Swing seen; double stall = 0;
  for (int second = 1; second <= seconds; ++second) {
    const double load = second % 60 >= 20 && second % 60 < 32 ? strength : 1.0, updates = second % 60 >= 45 && second % 60 < 50 ? 10 : 40;
    const double scale = c.scalePermille() / 1000.0;
    const double capture = (scale > 0.99 ? 10.5 : scale > 0.6 ? 19.0 : 16.5) * load;
    // Convert and compare on every tick, the encoder only on a changed one.
    const double same = (3.0 * scale * scale + 5.0) * load, changed = same + (8.0 + 8.0 * scale * scale) * load;
    const double average = capture + 0.63 * same + 0.37 * changed, room = 1000 - stall;
    const double ticks = std::min({updates, double(c.fps()), room / average}) * (room / 1000);
    EncodeHostWindow window{1.0, std::min(room, ticks * average), 0, 0, uint32_t(ticks * 0.37)};
    window.fixedMs = capture * window.frames; window.scalableMs = changed * window.frames;
    if (taken) window.captured = uint32_t(ticks);
    if (cpu) window.cpuFrames = window.frames;
    seen.frames += window.frames; stall = 0;
    const auto before = c.size();
    if (c.observe(window, std::nullopt, start + std::chrono::seconds(second), cpu)) { ++seen.sizes; stall = 400; seen.frozenMs += stall; }
    require((c.size() != before) == (stall > 0), "A size change was not reported");
    if (c.scalePermille() < 1000) ++seen.smaller;
    seen.lowestPermille = std::min(seen.lowestPermille, c.scalePermille());
  }
  return seen;
}
}

int main() {
  int checks = 0;
  try {
    // Owned outputs: portrait up to 2160x3840, longer side 3840, 8,294,400 pixels.
    require(ownedOutputSize(1080, 2400) && ownedOutputSize(2160, 3840) && ownedOutputSize(3840, 2160) && ownedOutputSize(320, 180), "Valid owned sizes refused");
    require(ownedOutputSize(2162,3840)&&ownedOutputSize(3840,3840)&&ownedOutputSize(3842,2160)&&ownedOutputSize(2400,3458)&&!ownedOutputSize(1081,2400)&&!ownedOutputSize(318,2400)&&!ownedOutputSize(UINT64_MAX,UINT64_MAX), "Owned geometry representability/alignment rule");
    require(encodedPictureSize(16,16)&&encodedPictureSize(1080,2400)&&encodedPictureSize(2160,3842)&&!encodedPictureSize(14,16), "Encoded picture rule");
    ++checks;

    // session.start parsing: exact marker, separate-v1 and four limits.
    const std::string base = R"({"type":"session.start","sessionId":"00000000-0000-0000-0000-000000000001","mode":"stream","resizeProtocol":"epoch-v1","viewportEncoderLimitsProtocol":"separate-v1","monitor":"0","width":3840,"height":3840,"fps":60,"epoch":0)";
    const auto request = streamSizeRequest(parse(base + R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})"));
    require(request && request->maxWidth == 3840 && request->maxHeight == 3840 && request->maxPixels == 8294400 && request->maxPixelRate == 0, "Decoder limits not parsed");
    require(!streamSizeRequest(parse(base + "}")), "A released session.start opted in");
    for (const auto* bad : {R"(,"streamSizeProtocol":"stream-size-unknown","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})",
                            R"(,"streamSizeProtocol":"stream-size-v1"})",
                            R"(,"decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":4096,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":1}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294401,"maxPixelRate":0}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0,"extra":1}})",
                            R"(,"streamSizeProtocol":"stream-size-v1","mediaProtocol":"tracks-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})"}) {
      bool refused = false; try { (void)streamSizeRequest(parse(base + bad)); } catch (...) { refused = true; }
      require(refused, "Malformed stream size request accepted");
    }
    {
      bool refused = false; auto without = std::string(base); without.replace(without.find("separate-v1"), 11, "separate-v2");
      try { (void)streamSizeRequest(parse(without + R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})")); } catch (...) { refused = true; }
      require(refused, "stream-size-v1 without separate-v1 accepted");
    }
    // The administrator cap is optional: unset or invalid means none.
    require(!streamPixelCap(parse("{}")) && !streamPixelCap(parse(R"({"videoPixelBudget":5})")) && streamPixelCap(parse(R"({"videoPixelBudget":2073600})")) == 2073600ull, "Administrator cap parsing");
    ++checks;

    // A portrait box (two per-side ceilings) only with the marker.
    const auto portraitBox = parse(base + R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":0}})");
    require(viewportEncoderLimits(portraitBox)->height == 3840, "Portrait box refused with the marker");
    { bool refused = false; try { (void)viewportEncoderLimits(parse(base + "}")); } catch (...) { refused = true; } require(refused, "A 3840-row box accepted without the marker"); }
    // A portrait initial viewport (a phone's own pixels) with the portrait box.
    {
      const std::string initial = R"({"type":"session.start","sessionId":"00000000-0000-0000-0000-000000000001","mode":"stream","resizeProtocol":"epoch-v1","viewportEncoderLimitsProtocol":"separate-v1","monitor":"0","width":3840,"height":3840,"fps":60,"epoch":0,"initialViewport":{"protocol":"epoch-v1","sessionId":"00000000-0000-0000-0000-000000000001","requestId":"00000000-0000-0000-0000-000000000003","resizeId":"00000000-0000-0000-0000-000000000004","monitor":"0","width":1080,"height":2400,"fps":60,"epoch":1})";
      const auto viewport = initialViewportRequest(parse(initial + R"(,"streamSizeProtocol":"stream-size-v1","decoderLimits":{"maxWidth":3840,"maxHeight":3840,"maxPixels":8294400,"maxPixelRate":248832000}})"));
      require(viewport && viewport->width == 1080 && viewport->height == 2400, "Portrait initial viewport refused");
      bool refused = false; try { (void)initialViewportRequest(parse(initial + "}")); } catch (...) { refused = true; }
      require(refused, "A portrait box without stream-size-v1 accepted");
    }
    // Resize requests carry owned sizes: portrait accepted, beyond refused.
    const auto resize = [](int w, int h) { return parse(R"({"type":"stream.resize","sessionId":"00000000-0000-0000-0000-000000000001","requestId":"r1","resizeId":"00000000-0000-0000-0000-000000000002","monitor":"0","width":)" + std::to_string(w) + R"(,"height":)" + std::to_string(h) + R"(,"fps":60,"epoch":2})"); };
    require(streamResizeRequest(resize(1080, 2400)).height == 2400 && streamResizeRequest(resize(2160, 3840)).height == 3840, "Portrait resize refused");
    require(streamResizeRequest(resize(2400,3458)).height==3458,"Representable resize above4K refused");
    {bool refused=false;try{(void)streamResizeRequest(resize(2401,3458));}catch(...){refused=true;}require(refused,"Odd owned resize accepted");}
    // Capability modes stay within the released bounds.
    require(advertisedOwnedModes(1920, 1080) == R"(,"modes":[{"width":1920,"height":1080,"refreshRate":60}])", "Landscape mode changed");
    require(advertisedOwnedModes(1080, 2400) == R"(,"modes":[{"width":1920,"height":1080,"refreshRate":60}])", "Portrait output advertised a mode released brokers refuse");
    require(advertisedOwnedModes(2560, 1440).find("2560") != std::string::npos && advertisedOwnedModes(1081, 2400).empty(), "Owned mode advertisement");
    ++checks;

    // Ceilings: a declared 4K30 decoder lets a portrait phone stream 1:1.
    {
      EncodeScaleController phoneStream(bounds(1080, 2400, phone));
      require(phoneStream.size() == std::pair{1080, 2400} && phoneStream.reason() == EncodeLimit::none && phoneStream.scalePermille() == 1000, "A portrait phone was not encoded 1:1");
      // 1440x3200 at 60 fps exceeds a 4K30-class decoder slightly; a 4K60 one takes it.
      EncodeScaleController hidpi(bounds(1440, 3200, phone));
      require(hidpi.reason() == EncodeLimit::decoderRate && hidpi.size().first >= 1340 && hidpi.size().first < 1440, "1440x3200 at 60 fps within a 4K30 decoder rate");
      require(EncodeScaleController(bounds(1440, 3200, fast)).size() == std::pair{1440, 3200}, "1440x3200 reduced for a 4K60 decoder");
      // 4K60 exceeds the declared rate: about 71 %, decoder_rate.
      EncodeScaleController uhd(bounds(3840, 2160, phone));
      const auto [w, h] = uhd.size();
      require(uhd.reason() == EncodeLimit::decoderRate && streamMacroblocks(w, h) * 256 * 60 <= phone.maxPixelRate && streamMacroblocks(w, h) * 256 * 60 >= phone.maxPixelRate * 95 / 100, "Declared decoder rate not applied");
      // At 30 fps the same decoder takes 4K.
      require(EncodeScaleController(bounds(3840, 2160, phone, 30)).size() == std::pair{3840, 2160}, "4K30 reduced for a 4K30 decoder");
      // A decoder limited to 2304 rows scales a portrait output by its height.
      DecoderLimits tall = phone; tall.maxHeight = 2304;
      EncodeScaleController limited(bounds(1440, 3200, tall));
      require(limited.size().second <= 2304 && limited.size().second >= 2290 && limited.reason() == EncodeLimit::decoderSize, "Decoder height limit");
      // Padding to whole macroblocks never exceeds the frame limit.
      EncodeScaleController padded(bounds(2398, 3458, windows, 30));
      require(streamMacroblocks(padded.size().first, padded.size().second) <= 32400 && padded.size().first >= 2380, "Macroblock padding exceeded one 4K frame");
      // The administrator cap binds where set.
      EncodeScaleController capped(bounds(2960, 760, phone, 60, 1036800));
      require(capped.reason() == EncodeLimit::adminCap && uint64_t(capped.size().first) * capped.size().second <= 1036800, "Administrator cap not applied");
      // Without a cap or a declared rate limit nothing below 4K is reduced.
      require(EncodeScaleController(bounds(3440, 1440, fast)).size() == std::pair{3440, 1440} && EncodeScaleController(bounds(3840, 2160, fast)).size() == std::pair{3840, 2160}, "Reduced without a reason");
      // A Fold connected folded (1248x1868), then unfolded (2448x1848): the box
      // stays the per-side 3840 ceilings, so the unfolded output is encoded
      // whole (field data: a first-viewport box gave 1248x942).
      require(EncodeScaleController(bounds(1248, 1868, fast)).size() == std::pair{1248, 1868} && EncodeScaleController(bounds(2448, 1848, fast)).size() == std::pair{2448, 1848}, "A Fold unfolded after connecting folded was not encoded whole");
    }
    ++checks;

    // A software decoder without a declared rate starts at the released safe
    // budget (today's behaviour) and goes to full size only with measured
    // headroom from the client.
    {
      const auto start = Clock::now();
      EncodeScaleController soft(bounds(3840, 2160, windows), {}, start);
      const auto released = streamEncodeSize(3840, 2160, 3840, 2160, 60, streamPixelBudgetDefault);
      require(std::abs(soft.size().first - released.first) <= 16 && soft.reason() == EncodeLimit::decoderRate, "Undeclared rate did not start at the released budget");
      require(!soft.observe(still(), std::nullopt, start + std::chrono::seconds(3)) && !soft.observe(still(), std::nullopt, start + std::chrono::seconds(4)), "Stepped above the safe budget without client measurement");
      require(soft.observe(still(), ClientDecodeReport{150, 0}, start + std::chrono::seconds(5)), "Client headroom did not lift the safe budget");
      require(soft.size() == std::pair{3840, 2160} && soft.reason() == EncodeLimit::none, "Full size not reached");
      // 4K60 at 30 fps is within the safe budget: full size at once.
      require(EncodeScaleController(bounds(3840, 2160, windows, 30)).size() == std::pair{3840, 2160}, "4K30 reduced for a software decoder");
    }
    ++checks;

    // Host overload, a hardware encoder (the rule is every encoder's): after two
    // windows, at most every three seconds, the rate goes first (no new encoder),
    // to the highest rung the measured work fits at 75 %; the size only when the
    // lowest rate still cannot be held, to 0.75 first; after ten seconds of calm
    // the size comes back first, then the rate one rung at a time.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(1080, 2400, phone), {}, start);
      const auto overloaded = motion(43, 3, 20);  // 23 ms a frame: fits 30 fps at 75 %, not 45
      require(!c.observe(overloaded, std::nullopt, start + std::chrono::seconds(1)), "One overloaded window changed something");
      require(!c.observe(overloaded, std::nullopt, start + std::chrono::milliseconds(2000)) && c.fps() == 60, "Changed within three seconds of the start");
      require(!c.observe(overloaded, std::nullopt, start + std::chrono::seconds(3)), "A rate step restarted the encoder");
      require(c.fps() == 30 && c.size() == std::pair{1080, 2400} && c.reason() == EncodeLimit::hostCpu && c.memory().fps == 30, "Sustained overload did not lower the rate first");
      // Overload right after a change: no second change before three seconds.
      const auto still30 = motion(26, 3, 60);  // 63 ms a frame: 30 fps not held either
      require(!c.observe(still30, std::nullopt, start + std::chrono::seconds(4)) && !c.observe(still30, std::nullopt, start + std::chrono::seconds(5)) && c.size().first == 1080, "Changed again within three seconds");
      // Those two windows counted; three seconds after the rate step the size goes, to 0.75.
      require(c.observe(still30, std::nullopt, start + std::chrono::seconds(7)) && std::abs(c.size().first - 1080 * 0.75) <= 4 && c.fps() == 30, "30 fps not held did not step the size to 0.75");
      require(c.memory().pixels == uint64_t(c.size().first) * c.size().second && c.memory().reason == EncodeLimit::hostCpu, "Overload not remembered");
      // Calm: the size back first, then the rate one rung at a time.
      const auto light = motion(30, 1, 4, 0.2);
      auto at = start + std::chrono::seconds(17);
      (void)c.observe(light, std::nullopt, at); at += std::chrono::seconds(2);
      require(c.observe(light, std::nullopt, at) && c.size() == std::pair{1080, 2400} && c.fps() == 30, "Calm did not restore the size before the rate");
      at += std::chrono::seconds(2); (void)c.observe(light, std::nullopt, at); require(c.fps() == 45, "Calm did not raise the rate to 45");
      at += std::chrono::seconds(2); (void)c.observe(light, std::nullopt, at);
      require(c.fps() == 60 && c.reason() == EncodeLimit::none && c.memory().pixels == 0 && c.memory().fps == 0, "Calm did not restore 60 fps");
    }
    ++checks;

    // The client's decoder at 60 fps: the rate first as well, to the rung its busy share fits at 750 per mille.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(2560, 1440, fast), {}, start);
      require(!c.observe(still(), ClientDecodeReport{960, 10}, start + std::chrono::seconds(3)), "One busy report changed something");
      require(!c.observe(still(), ClientDecodeReport{960, 10}, start + std::chrono::seconds(4)), "A rate step restarted the encoder");
      require(c.fps() == 45 && c.size() == std::pair{2560, 1440} && c.reason() == EncodeLimit::decoderLoad, "A busy client decoder did not lower the rate first (960 * 45/60 = 720)");
    }
    ++checks;

    // A client decoder that holds 90 a second and not 120 (field: 6.8 ms a picture on integrated graphics, a 144 fps
    // stream): down to the rate its busy share fits, and it stays there; the next rate is not tried while the
    // client's own measure says it would not fit.
    {
      const auto start = Clock::now(); auto at = start;
      EncodeScaleController c(bounds(1692, 970, fast, 144), {}, start);
      const auto busyAt = [&] { return ClientDecodeReport{std::min(1000, int(6.8 * c.fps())), c.fps() >= 120 ? 120 : 10}; };
      int changes = 0, last = c.fps(), lowest = 144, highestAfterDown = 0;
      for (int second = 1; second <= 600; ++second) {
        at = start + std::chrono::seconds(second); (void)c.observe(still(), busyAt(), at, false, 144);
        if (c.fps() != last) { ++changes; last = c.fps(); }
        lowest = std::min(lowest, c.fps()); if (second > 30) highestAfterDown = std::max(highestAfterDown, c.fps());
      }
      require(lowest == 90 && c.fps() == 90 && highestAfterDown == 90 && changes == 1 && c.reason() == EncodeLimit::decoderLoad, "A decoder that holds 90 fps was sent another rate again and again");
      // The client gets faster (the other stream it was decoding ends): 3 ms a picture fits 144, one rate at a time.
      for (int second = 601; second <= 700; ++second) { at = start + std::chrono::seconds(second); (void)c.observe(still(), ClientDecodeReport{int(3.0 * c.fps()), 5}, at, false, 144); }
      require(c.fps() == 144 && c.reason() == EncodeLimit::none, "A client with room again did not get its rate back");
    }
    ++checks;
    // The reason a rate is held reads the side that has no room now (field 2026-11-30: a 120 fps game to a 180 Hz
    // display, the Host 2 ms a picture, the client's decoder 5.25 ms; the rate was held by the client's decoder
    // while the reason still said the Host's CPU, from the step down at the start).
    {
      const auto start = Clock::now(); auto at = start;
      EncodeScaleController c(bounds(1920, 1080, fast, 180), EncodeScaleMemory{0, EncodeLimit::hostCpu, 120, false}, start);
      require(c.fps() == 120 && c.reason() == EncodeLimit::hostCpu, "Fixture: the rate learned at the start");
      for (int second = 1; second <= 120; ++second) { at = start + std::chrono::seconds(second); (void)c.observe(still(), ClientDecodeReport{int(5.25 * c.fps()), 5}, at, false, 180); }
      require(c.fps() == 120 && c.reason() == EncodeLimit::decoderLoad, "A rate the client's decoder held was put down to the Host's CPU");
      // The client gets faster: the rate goes up and nothing holds it.
      for (int second = 121; second <= 300; ++second) { at = start + std::chrono::seconds(second); (void)c.observe(still(), ClientDecodeReport{int(3.0 * c.fps()), 5}, at, false, 180); }
      require(c.fps() == 180 && c.reason() == EncodeLimit::none, "A client with room did not get the display's rate");
    }
    ++checks;
    // A client that reports only a backlog (no busy share): a rate that fails soon after it is tried waits twice as
    // long each time, so the stream is not taken up and down every ten seconds; a minute at a rate clears the wait.
    {
      const auto start = Clock::now(); auto at = start;
      EncodeScaleController c(bounds(1692, 970, fast, 144), {}, start);
      const auto backlog = [&] { return ClientDecodeReport{-1, c.fps() >= 120 ? 400 : 0}; };
      std::vector<int> ups; int last = c.fps();
      for (int second = 1; second <= 900; ++second) {
        at = start + std::chrono::seconds(second); (void)c.observe(still(), backlog(), at, false, 144);
        if (c.fps() > last) ups.push_back(second);
        last = c.fps();
      }
      require(ups.size() >= 3 && ups.size() <= 7, "The retries of a failing rate did not thin out (every 15 s would be 60 in 15 minutes)");
      for (size_t n = 2; n < ups.size(); ++n) require(ups[n] - ups[n - 1] >= ups[n - 1] - ups[n - 2], "A later retry came sooner than the one before");
      // The backlog ends: after a minute at the next rate the wait is the short one again.
      for (int second = 901; second <= 1400; ++second) { at = start + std::chrono::seconds(second); (void)c.observe(still(), ClientDecodeReport{-1, 0}, at, false, 144); }
      require(c.fps() == 144, "A client without a backlog did not get its rate back");
    }
    ++checks;

    // Field case (a VM composed on Microsoft Basic Render): capture alone over the budget is never
    // answered with a smaller picture (it reads the source at full size anyway, so text only blurs), and a
    // picture made small earlier comes back when the thread has room, even while capture paces the frames.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(2460, 1240, fast), {}, start);
      const auto captureBound = motion(40, 14, 2);  // 14 ms of capture, 2 ms of encode: 40 of 60 fps, thread saturated
      auto at = start;
      for (int i = 0; i < 6; ++i) { at += std::chrono::seconds(2); require(!c.observe(captureBound, std::nullopt, at), "A capture-bound overload made the picture smaller"); }
      require(c.size() == std::pair{2460, 1240}, "The size changed under a capture-bound overload");
      // Made small before (carried from an earlier step down), then capture still slow but the thread at 40 %:
      // the per-frame projection has no room (8 + 3.5 ms of 11.7), the busy share does.
      EncodeScaleController shrunk(bounds(2460, 1240, fast), {1864ull * 938, EncodeLimit::hostCpu}, start);
      require(shrunk.size().first < 2000, "Carried size setup");
      const auto paced = motion(35, 8, 3.5, 0.40);
      at = start + std::chrono::seconds(11);
      (void)shrunk.observe(paced, std::nullopt, at); at += std::chrono::seconds(2);
      require(shrunk.observe(paced, std::nullopt, at) && shrunk.size() == std::pair{2460, 1240} && shrunk.reason() == EncodeLimit::none, "A slow-capture stream with room did not come back to full size");
      // The same frames with the thread saturated stay small (no step up into an overload).
      EncodeScaleController busy(bounds(2460, 1240, fast), {1864ull * 938, EncodeLimit::hostCpu}, start);
      const auto saturated = motion(35, 8, 3.5, 0.69);
      at = start + std::chrono::seconds(11);
      (void)busy.observe(saturated, std::nullopt, at); at += std::chrono::seconds(2);
      require(!busy.observe(saturated, std::nullopt, at) && busy.size().first < 2000, "Stepped up with the thread at 69 %");
    }
    ++checks;

    // A software encoder's own overload lowers the capture rate only (60 -> 30
    // here: the measured 30 ms fits neither 45 nor 30 fps at 75 %), never the
    // size: its pictures are the CPU's, and a smaller one costs the CPU more
    // (field 2026-12-19). A hardware encoder with GPU pictures still gets a
    // smaller one, to 0.75, below that only while 30 fps still cannot be held,
    // never below 0.5. Calm restores the size first, then the rate. (Size first
    // took a field stream to a quarter of 5120x1440 under x264.)
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(5120, 1440, fast), {}, start);
      require(c.fps() == 60 && c.size() == std::pair{3840, 1080}, "Start");  // the 4K decoder bound
      EncodeScaleController x(StreamSizeBounds{5120, 1440, 60, 5120, 5120, DecoderLimits{5120, 5120, 7372800, 7372800ull * 60}, {}}, {}, start);
      require(x.fps() == 60 && x.size() == std::pair{5120, 1440} && x.reason() == EncodeLimit::none, "Full size at the start");
      const auto heavy = motion(33, 3, 27);  // 30 ms a frame at 60 fps: busy, 33 fps
      require(!x.observe(heavy, std::nullopt, start + std::chrono::seconds(2), true), "One overloaded window changed something");
      require(!x.observe(heavy, std::nullopt, start + std::chrono::seconds(3), true), "A rate step restarted the encoder");
      require(x.fps() == 30 && x.size() == std::pair{5120, 1440} && x.scalePermille() == 1000, "The rate did not go first");
      require(x.reason() == EncodeLimit::hostCpu && x.memory().fps == 30, "The rate step was not reported or remembered");
      // 30 fps not held either: the size stays.
      const auto still30 = motion(26, 3, 60);
      auto at = start + std::chrono::seconds(3);
      for (int i = 0; i < 20; ++i) { at += std::chrono::seconds(2); require(!x.observe(still30, std::nullopt, at, true), "x264 got a smaller picture for the Host's overload"); }
      require(x.size() == std::pair{5120, 1440} && x.fps() == 30 && x.reason() == EncodeLimit::hostCpu && x.memory().pixels == 0, "x264 at a rate it cannot hold");
      // Calm: the rate back, one rung at a time.
      const auto light = motion(30, 1, 4, 0.2);
      at += std::chrono::seconds(10);
      (void)x.observe(light, std::nullopt, at, true); at += std::chrono::seconds(2);
      require(!x.observe(light, std::nullopt, at, true) && x.fps() == 45, "Calm did not raise the rate to 45");
      at += std::chrono::seconds(2); (void)x.observe(light, std::nullopt, at, true);
      require(x.fps() == 60 && x.reason() == EncodeLimit::none && x.memory().pixels == 0 && x.memory().fps == 0, "Calm did not restore 60 fps");
      // A hardware encoder with GPU pictures: the size steps, to 0.75 first, then never below 0.5.
      EncodeScaleController g(StreamSizeBounds{5120, 1440, 60, 5120, 5120, DecoderLimits{5120, 5120, 7372800, 7372800ull * 60}, {}}, {}, start);
      (void)g.observe(onGpu(g, heavy), std::nullopt, start + std::chrono::seconds(2));
      require(!g.observe(onGpu(g, heavy), std::nullopt, start + std::chrono::seconds(3)) && g.fps() == 30 && g.size() == std::pair{5120, 1440}, "The GPU's rate did not go first");
      require(!g.observe(onGpu(g, still30), std::nullopt, start + std::chrono::seconds(5)), "One window");
      require(g.observe(onGpu(g, still30), std::nullopt, start + std::chrono::seconds(6)) && g.fps() == 30 && std::abs(g.size().first - 5120 * 0.75) <= 8, "30 fps not held did not step the size to 0.75");
      at = start + std::chrono::seconds(6);
      for (int i = 0; i < 20; ++i) { at += std::chrono::seconds(2); (void)g.observe(onGpu(g, still30), std::nullopt, at); }
      require(g.size().first >= 2560 - 8 && g.size().first < 3840 - 8 && g.fps() == 30, "The Host's floor is half the source");
      at += std::chrono::seconds(10);
      (void)g.observe(onGpu(g, light), std::nullopt, at); at += std::chrono::seconds(2);
      require(g.observe(onGpu(g, light), std::nullopt, at) && g.size() == std::pair{5120, 1440} && g.fps() == 30, "Calm did not restore the size before the rate");
      // A resize restart keeps the rate it learned; a hardware encoder follows the same rate-first rule.
      EncodeScaleController carried(StreamSizeBounds{2560, 1440, 60, 5120, 5120, DecoderLimits{5120, 5120, 7372800, 7372800ull * 60}, {}}, {0, EncodeLimit::hostCpu, 30}, start);
      require(carried.fps() == 30 && carried.size() == std::pair{2560, 1440} && carried.reason() == EncodeLimit::hostCpu, "A remembered rate was not applied");
      EncodeScaleController gpu(StreamSizeBounds{5120, 1440, 60, 5120, 5120, DecoderLimits{5120, 5120, 7372800, 7372800ull * 60}, {}}, {}, start);
      (void)gpu.observe(heavy, std::nullopt, start + std::chrono::seconds(2));
      require(!gpu.observe(heavy, std::nullopt, start + std::chrono::seconds(3)) && gpu.fps() == 30 && gpu.size().first == 5120, "A hardware encoder's overload did not lower the rate first");
    }
    ++checks;

    // A picture the CPU makes is never made smaller for the Host's own overload (field 2026-12-19: shrinking took the
    // CPU longer than the whole full-size tick, and the picture blurred and came back once a minute). The rate still
    // gives way first.
    {
      const auto start = Clock::now();
      const auto hopeless = onCpu(motion(16, 12, 50));  // 62 ms a frame: 16 fps, whatever the rate asked for
      EncodeScaleController c(bounds(2688, 1340, fast), {}, start);
      auto at = start;
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); require(!c.observe(hopeless, std::nullopt, at, true), "A CPU picture was made smaller for the Host's overload"); }
      require(c.size() == std::pair{2688, 1340} && c.fps() == 30 && c.reason() == EncodeLimit::hostCpu && c.memory().pixels == 0 && c.memory().fps == 30, "A CPU picture's overload did not keep the size and lower the rate");
      // The same for an encoder in the GPU that is fed by the CPU.
      EncodeScaleController fed(bounds(2688, 1340, fast), {}, start); at = start;
      for (int i = 0; i < 20; ++i) { at += std::chrono::seconds(1); require(!fed.observe(hopeless, std::nullopt, at), "A GPU encoder fed by the CPU got a smaller picture"); }
      require(fed.fps() == 30 && fed.size() == std::pair{2688, 1340}, "A GPU encoder fed by the CPU");
      // The client's decoder still gets a smaller picture, by its own measure alone.
      EncodeScaleController both(bounds(2688, 1340, fast), {}, start); at = start;
      for (int i = 0; i < 8; ++i) { at += std::chrono::seconds(1); (void)both.observe(hopeless, ClientDecodeReport{950, 0}, at, true); }
      require(both.fps() == 30 && both.reason() == EncodeLimit::decoderLoad && std::abs(both.scalePermille() - int(std::lround(1000 * std::sqrt(750.0 / 950)))) <= 2, "The client's overload did not size a CPU picture by its own measure");
      // The client has room again while the Host still has none: whole again, once, by the client's word alone.
      int changes = 0;
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); changes += both.observe(hopeless, ClientDecodeReport{300, 0}, at, true); }
      require(changes == 1 && both.size() == std::pair{2688, 1340} && both.fps() == 30 && both.reason() == EncodeLimit::hostCpu, "A CPU picture stayed small after its client recovered");
    }
    ++checks;

    // A desktop whose GPU makes the whole picture, starved so that even 30 fps cannot be held (a game): the size goes
    // down once. The smaller picture is the CPU's, which must not be read as "the CPU makes this desktop's pictures"
    // and send it back up, or the encoder restarts every three seconds.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(2560, 1440, fast), {}, start); auto at = start; int changes = 0;
      for (int second = 0; second < 300; ++second) {
        at += std::chrono::seconds(1);
        const bool whole = c.scalePermille() >= 999; const double cost = whole ? 38 : 31;  // ms a tick: the GPU's, or the CPU's smaller one
        const uint32_t frames = uint32_t(std::min<double>(c.fps(), 1000 / cost));
        changes += c.observe(onGpu(c, motion(frames, whole ? 8 : 14, cost - (whole ? 8 : 14), std::min(0.99, frames * cost / 1000))), std::nullopt, at);
      }
      require(changes >= 1 && changes <= 2 && c.size().first < 2560, "A starved GPU changed the picture's size again and again");
      // The GPU has time again: whole, and it stays.
      changes = 0;
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); changes += c.observe(onGpu(c, motion(uint32_t(c.fps()), 1, 3, 0.2)), std::nullopt, at); }
      require(changes == 1 && c.size() == std::pair{2560, 1440} && c.fps() == 60, "A GPU with room did not get its whole picture back");
      // A window of CPU pictures at full size (lossless tiles read the picture) and then the GPU's again: as before.
      EncodeScaleController tiles(bounds(2560, 1440, fast), {}, start); at = start; changes = 0;
      for (int i = 0; i < 6; ++i) { at += std::chrono::seconds(1); changes += tiles.observe(onCpu(motion(15, 12, 50)), std::nullopt, at); }
      require(!changes && tiles.fps() == 30, "Read-back pictures of a GPU desktop were made smaller");
      for (int i = 0; i < 3; ++i) { at += std::chrono::seconds(1); changes += tiles.observe(onGpu(tiles, motion(26, 8, 30)), std::nullopt, at); }
      require(changes == 1 && tiles.size().first < 2560, "The GPU's own pictures lost their size steps after a read-back");
    }
    ++checks;

    // A source beyond the safe budget of a client that declared no rate starts smaller; the Host's own overload
    // lowers its rate and must not take it above that budget.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(3840, 2160, windows), {}, start); auto at = start; const auto first = c.size();
      require(first.first < 3840, "Safe start");
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); require(!c.observe(onCpu(motion(12, 20, 60)), ClientDecodeReport{300, 0}, at, true), "The Host's overload changed the size of a safe start"); }
      require(c.size() == first && c.fps() == 30, "Safe start under the Host's overload");
      // Carried over a resize restart the same.
      EncodeScaleController again(bounds(3840, 2160, windows), {0, EncodeLimit::hostCpu, 30}, start); at = start;
      for (int i = 0; i < 20; ++i) { at += std::chrono::seconds(1); require(!again.observe(onCpu(motion(12, 20, 60)), ClientDecodeReport{300, 0}, at, true), "A carried rate changed the size of a safe start"); }
      require(again.size() == first && again.fps() == 30, "A carried rate at a safe start");
      // Made smaller still for the client, which then has room: back to where it started and not above, the Host has none.
      for (int i = 0; i < 4; ++i) { at += std::chrono::seconds(1); (void)c.observe(onCpu(motion(12, 20, 60)), ClientDecodeReport{960, 0}, at, true); }
      require(c.size().first < first.first, "The client's overload at a safe start");
      int changes = 0;
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); changes += c.observe(onCpu(motion(12, 20, 60)), ClientDecodeReport{300, 0}, at, true); }
      require(changes == 1 && c.size() == first && c.memory().pixels == 0, "A safe start did not get its own size back, or went above it");
    }
    ++checks;

    // The client's side of a CPU Host that is behind all the time (62 ms a picture).
    {
      const auto start = Clock::now(); const auto hopeless = onCpu(motion(16, 12, 50));
      // One late report now and then is no overload of the client's.
      EncodeScaleController blip(bounds(2688, 1340, fast), {}, start); auto at = start; int changes = 0;
      for (int i = 1; i <= 300; ++i) { at += std::chrono::seconds(1); changes += blip.observe(hopeless, i % 20 == 0 ? ClientDecodeReport{950, 140} : ClientDecodeReport{300, 0}, at, true); }
      require(changes == 0 && blip.size() == std::pair{2688, 1340}, "One late report of the client changed the size");
      // A client that falls behind at full size only, and says so by its backlog alone: the size is tried again later
      // each time (10, 20, 40, 80, 160, 320 s), and what a late report calls an overload has its name.
      EncodeScaleController only(bounds(2688, 1340, fast), {}, start); at = start; changes = 0; int late = 0;
      for (int i = 1; i <= 900; ++i) {
        at += std::chrono::seconds(1);
        const bool changed = only.observe(hopeless, only.scalePermille() >= 999 ? ClientDecodeReport{300, 400} : ClientDecodeReport{200, 0}, at, true);
        changes += changed; if (i > 450) late += changed;
        require(only.scalePermille() >= 999 || only.reason() == EncodeLimit::decoderLoad, "A smaller picture without its reason");
      }
      require(changes >= 3 && changes <= 13 && late <= 4, "A client behind at full size only was sent up and down");
      // The same on a GPU Host with room.
      EncodeScaleController room(bounds(2688, 1340, fast), {}, start); at = start; changes = 0;
      for (int i = 1; i <= 900; ++i) { at += std::chrono::seconds(1); changes += room.observe(onGpu(room, motion(uint32_t(room.fps()), 1, 3, 0.2)), room.scalePermille() >= 999 ? ClientDecodeReport{300, 400} : ClientDecodeReport{200, 0}, at); }
      require(changes >= 3 && changes <= 13, "A GPU Host sent such a client up and down");
      // Small from the start, and only the Host is behind: after a resize that carried what the client had asked for,
      // and after a GPU encoder gave way to x264 while the picture was small.
      for (const auto reason : {EncodeLimit::decoderLoad, EncodeLimit::hostCpu}) {
        EncodeScaleController carried(bounds(2688, 1340, fast), {2016ull * 1004, reason, 30}, start); at = start; changes = 0;
        require(carried.size().first < 2688, "Carried small size");
        for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); changes += carried.observe(hopeless, ClientDecodeReport{300, 0}, at, true); }
        require(changes == 1 && carried.size() == std::pair{2688, 1340} && carried.fps() == 30 && carried.memory().pixels == 0 && carried.reason() == EncodeLimit::hostCpu, "A CPU picture that started small stayed small");
      }
      // A source the client cannot take whole: back to its limit, not to the half it once asked for.
      EncodeScaleController limited(bounds(5120, 1440, fast), {}, start); at = start; const auto whole = limited.size();
      for (int i = 0; i < 8; ++i) { at += std::chrono::seconds(1); (void)limited.observe(hopeless, ClientDecodeReport{990, 0}, at, true); }
      require(limited.size().first < whole.first, "The client's overload at its limit");
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(1); (void)limited.observe(hopeless, ClientDecodeReport{300, 0}, at, true); }
      require(limited.size() == whole, "A picture at the client's limit stayed small");
    }
    ++checks;

    // A tick whose new frame is the same picture kept up: 59 frames taken of 60 asked for and 20 of them changed is
    // no overload, 40 taken is.
    {
      const auto start = Clock::now();
      EncodeScaleController c(bounds(1920, 1080, fast), {}, start); auto at = start;
      auto window = motion(20, 4, 14, 0.95); window.captured = 59; window.cpuFrames = 20;
      for (int i = 0; i < 20; ++i) { at += std::chrono::seconds(1); require(!c.observe(window, std::nullopt, at, true) && c.fps() == 60 && c.reason() == EncodeLimit::none, "Unchanged frames were counted as missed ones"); }
      window.captured = 40;
      for (int i = 0; i < 4; ++i) { at += std::chrono::seconds(1); (void)c.observe(window, std::nullopt, at, true); }
      require(c.fps() == 30 && c.reason() == EncodeLimit::hostCpu && c.size() == std::pair{1920, 1080}, "A thread that misses the desktop's frames was not overloaded");
    }
    ++checks;

    // The field's swing, ten minutes of it: with what the released loop told, the picture goes down and back every minute;
    // with what the loop knows now it stays whole, and no fewer changes reach the encoder.
    Swing released, kept;
    {
      released = textDesktop(false, false, 1.3, 600); kept = textDesktop(true, true, 1.3, 600);
      require(released.sizes >= 20 && released.lowestPermille <= 500 && released.smaller >= 120, "The field's swing was not reproduced with the released inputs");
      // Each half of the fix alone, and a load no rule can carry: knowing the taken frames is not enough there.
      const auto taken = textDesktop(true, false, 1.7, 600), both = textDesktop(true, true, 1.7, 600);
      require(textDesktop(true, false, 1.3, 600).sizes == 0 && taken.sizes >= 10 && both.sizes == 0 && both.frames >= taken.frames, "A heavier load still moved the size");
      require(kept.sizes == 0 && kept.smaller == 0 && kept.lowestPermille == 1000, "A text desktop without a GPU still changed its size");
      require(kept.frames >= released.frames, "Full size carried fewer changes than the swing did");
    }
    ++checks;

    // Client decoder overload (busy share, or a growing backlog when the
    // client cannot measure busy time) steps down with decoder_load.
    {
      const auto start = Clock::now();
      EncodeScaleController busy(bounds(3840, 2160, phone, 30), {}, start);
      require(!busy.observe(still(), ClientDecodeReport{960, 10}, start + std::chrono::seconds(3)), "One busy report changed the scale");
      require(busy.observe(still(), ClientDecodeReport{960, 10}, start + std::chrono::seconds(4)), "A saturated client decoder did not step down");
      require(busy.reason() == EncodeLimit::decoderLoad && std::abs(busy.size().first - 3840 * std::sqrt(750.0 / 960)) <= 8, "Client busy step size");
      EncodeScaleController backlog(bounds(3840, 2160, phone, 30), {}, start);
      (void)backlog.observe(still(), ClientDecodeReport{-1, 600}, start + std::chrono::seconds(3));
      require(backlog.observe(still(), ClientDecodeReport{-1, 600}, start + std::chrono::seconds(4)) && std::abs(backlog.size().first - 3072) <= 8, "Client backlog step");
      // Repeated overload never goes below a quarter of the source.
      EncodeScaleController floor(bounds(3840, 2160, phone, 30), {}, start);
      auto at = start;
      for (int i = 0; i < 60; ++i) { at += std::chrono::seconds(2); (void)floor.observe(still(), ClientDecodeReport{1000, 5000}, at); }
      require(floor.size().first >= 960 && floor.size().first <= 1000, "Minimum scale");
    }
    ++checks;

    // What a session learned survives a resize restart (the next controller
    // starts at the sustained pixels) and is cleared by a full-size step up.
    {
      const auto start = Clock::now();
      EncodeScaleController carried(bounds(2400, 1080, phone), {1000000, EncodeLimit::hostCpu}, start);
      require(carried.reason() == EncodeLimit::hostCpu && uint64_t(carried.size().first) * carried.size().second <= 1000000 && uint64_t(carried.size().first) * carried.size().second >= 950000, "Remembered load not applied after a resize");
      require(!carried.observe(still(), std::nullopt, start + std::chrono::seconds(5)) && !carried.observe(still(), std::nullopt, start + std::chrono::seconds(6)), "Stepped up within ten seconds of a remembered overload");
      require(carried.observe(still(), std::nullopt, start + std::chrono::seconds(10)), "Calm did not step up ten seconds after a remembered overload");
      require(carried.size() == std::pair{2400, 1080} && carried.memory().pixels == 0, "Calm after a remembered overload did not restore full size");
    }
    ++checks;

    {
      const auto start = Clock::now();
      EncodeScaleController fallback(bounds(1280, 720, phone, 144), {}, start);
      for (int i = 1; i <= 16; ++i) {
        fallback.observe(still(), std::nullopt, start + std::chrono::seconds(i), true);
        require(fallback.fps() == 60 && fallback.size() == std::pair{1280, 720}, "Software fallback must retain full size at 60 fps");
      }
    }
    ++checks;

    // Client decoder report hand-over (service latch -> worker).
    {
      const auto packed = streamDecoderReport(parse(R"({"type":"stream.decoder","sessionId":"s","busy":930,"backlogMs":40})"));
      require(packed && *packed && unpackDecoderReport(*packed).busy == 930 && unpackDecoderReport(*packed).backlogMs == 40, "Decoder report packing");
      const auto unknown = streamDecoderReport(parse(R"({"type":"stream.decoder","sessionId":"s","busy":-1,"backlogMs":0})"));
      require(unknown && *unknown && unpackDecoderReport(*unknown).busy == -1, "Unmeasured busy share");
      require(streamDecoderMessage("s", *packed) == R"({"type":"stream.decoder","sessionId":"s","busy":930,"backlogMs":40})", "Worker message");
      for (const auto* bad : {R"({"type":"stream.decoder","sessionId":"s","busy":1001,"backlogMs":0})", R"({"type":"stream.decoder","sessionId":"s","busy":-2,"backlogMs":0})",
                              R"({"type":"stream.decoder","sessionId":"s","busy":5.5,"backlogMs":0})", R"({"type":"stream.decoder","sessionId":"s","busy":5,"backlogMs":60001})",
                              R"({"type":"stream.decoder","busy":5,"backlogMs":0})", R"({"type":"stream.decoder","sessionId":"s","busy":5,"backlogMs":0,"x":1})", R"({"type":"stream.decoders","sessionId":"s","busy":5,"backlogMs":0})"})
        require(!streamDecoderReport(parse(bad)), "Malformed decoder report accepted");
    }
    ++checks;
    std::cout << "{\"kind\":\"text-desktop-swing\",\"releasedSizeChanges\":" << released.sizes << ",\"releasedSecondsSmaller\":" << released.smaller << ",\"releasedFrames\":" << released.frames << ",\"sizeChanges\":" << kept.sizes << ",\"secondsSmaller\":" << kept.smaller << ",\"frames\":" << kept.frames << "}\n";
    std::cout << "{\"kind\":\"stream-size-v1\",\"checks\":" << checks << ",\"capture\":false,\"encoder\":false,\"display\":false,\"network\":false}\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
