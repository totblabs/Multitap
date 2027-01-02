#include "gpu_h264_policy.hpp"
#include "gpu_h264_amf_policy.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace {
int checks = 0;
void require(bool value, const char* reason) { ++checks; if (!value) throw std::runtime_error(reason); }
// An SPS written bit by bit, as a driver would, for the reader of gpu_h264_amf_policy.hpp.
struct Bits {
  std::vector<uint8_t> bytes; size_t at = 0;
  Bits& put(uint32_t value, int count) { while (count--) { if (at % 8 == 0) bytes.push_back(0); if (value >> count & 1) bytes.back() |= uint8_t(128 >> at % 8); ++at; } return *this; }
  Bits& ue(uint32_t value) { int length = 0; while ((uint64_t(value) + 1) >> (length + 1)) ++length; return put(0, length).put(value + 1, length + 1); }
};
struct Wanted { uint32_t profile = 66, level = 42, countType = 2, references = 1, width = 1920, height = 1080; bool interlaced = false, described = true, colours = true, full = false; uint32_t matrix = 6; bool hrd = true; };
std::vector<uint8_t> spsUnit(const Wanted& want) {
  Bits out; out.put(want.profile, 8).put(0xc0, 8).put(want.level, 8).ue(0).ue(0).ue(want.countType); if (!want.countType) out.ue(0);
  const uint32_t columns = (want.width + 15) / 16, rows = (want.height + 15) / 16;
  out.ue(want.references).put(0, 1).ue(columns - 1).ue((want.interlaced ? (rows + 1) / 2 : rows) - 1).put(!want.interlaced, 1); if (want.interlaced) out.put(0, 1);
  const uint32_t right = (columns * 16 - want.width) / 2, bottom = ((want.interlaced ? (rows + 1) / 2 * 2 : rows) * 16 - want.height) / (want.interlaced ? 4 : 2);
  out.put(1, 1).put(right || bottom, 1); if (right || bottom) out.ue(0).ue(right).ue(0).ue(bottom);
  out.put(want.described, 1);
  if (want.described) {
    out.put(1, 1).put(1, 8).put(0, 1).put(1, 1).put(5, 3).put(want.full, 1).put(want.colours, 1); if (want.colours) out.put(want.matrix, 8).put(want.matrix, 8).put(want.matrix, 8);
    out.put(0, 1).put(1, 1).put(0, 32 - 1).put(1, 1).put(0, 24).put(120, 8).put(1, 1);  // time scale: words with runs of zeros
    out.put(want.hrd, 1); if (want.hrd) out.ue(0).put(0x22, 8).ue(312499).ue(6666).put(1, 1).put(0xfffff, 20); out.put(0, 1); if (want.hrd) out.put(0, 1);
    out.put(0, 1).put(1, 1).put(1, 1).ue(0).ue(0).ue(16).ue(16).ue(0).ue(want.references);
  }
  out.put(1, 1); while (out.at % 8) out.put(0, 1);
  std::vector<uint8_t> unit{0, 0, 0, 1, 0x67}; int zeros = 0;
  for (const auto byte : out.bytes) { if (zeros >= 2 && byte <= 3) { unit.push_back(3); zeros = 0; } unit.push_back(byte); zeros = byte ? 0 : zeros + 1; }
  for (const auto byte : {0, 0, 0, 1, 0x68, 0xce, 0x3c, 0x80, 0, 0, 1, 0x65, 0x88, 0x84, 0x12}) unit.push_back(uint8_t(byte));
  return unit;
}
}
int main() {
  try {
    using namespace host::gpu;
    for (const uint64_t luid : {uint64_t(0), uint64_t(0x123456789abcdef0), UINT64_MAX}) {
      const auto text = adapterLuidText(luid);
      require(text.size() == 17 && parseAdapterLuid(text) == luid, "Adapter LUID lost bits or sign across text round trip");
    }
    for (const auto text : {"1", "0x123456789abcdef0", "12345678:1234567", "12345678:123456789", "12345678:1234567g", " 12345678:12345678", "12345678/12345678"})
      require(!parseAdapterLuid(text), "Noncanonical or overflowing adapter identity accepted");
    require(parseAdapterLuid("FFFFFFFF:FFFFFFFF") == UINT64_MAX, "Uppercase adapter identity lost bits");
    const Limits observed{16, 16, 12288, 12288, 400000, 24000000};
    for (const auto& shape : {std::array<uint32_t, 2>{7680, 4320}, {4320, 7680}, {10240, 2160}, {5120, 1440}})
      require(pictureFits(observed, shape[0], shape[1], 60), "Queried >4K/portrait/ultrawide capability was replaced by a product cap");
    require(pictureFits(observed, 3840, 2160, 60) && pictureFits(observed, 2560, 1440, 60), "Independent dual encoded pictures were incorrectly summed");
    require(!pictureFits(observed, 12290, 2160, 60), "Actual queried width limit ignored");
    require(!pictureFits(observed, 3841, 2160, 60), "Odd NV12 width accepted");
    require(!pictureFits(observed, UINT32_MAX, UINT32_MAX, UINT32_MAX), "Capability arithmetic overflow accepted");
    auto tight = observed; tight.maximumMacroblocks = 100;
    require(!pictureFits(tight, 1920, 1080, 60), "Actual queried macroblock limit ignored");
    tight = observed; tight.maximumMacroblocksPerSecond = 100;
    require(!pictureFits(tight, 1920, 1080, 60), "Actual queried throughput limit ignored");
    require(!pictureFits({}, 1920, 1080, 60), "Unobserved capability was treated as supported");
    // encoder-rate-v1: the stated figure of the cards seen (983,040) and the three field pictures it once held back.
    const uint64_t stated = 983040;
    require(!aboveStatedRate(stated, 1920, 1080, 120) && aboveStatedRate(stated, 1920, 1080, 121) && aboveStatedRate(stated, 1920, 1080, 144), "1920x1080 is above the stated figure from 121 a second");
    require(!aboveStatedRate(stated, 1580, 952, 165) && aboveStatedRate(stated, 1580, 952, 180), "1580x952 is above the stated figure from 166 a second");
    require(!aboveStatedRate(stated, 2708, 1340, 60) && aboveStatedRate(stated, 2708, 1340, 75), "2708x1340 is above the stated figure from 69 a second");
    require(!aboveStatedRate(0, 3840, 2160, 240) && !aboveStatedRate(stated, 1920, 1080, 0), "No stated figure, or no rate, is above nothing");
    require(aboveStatedRate(stated, UINT32_MAX, UINT32_MAX, UINT32_MAX), "Stated-rate arithmetic overflowed");
    for (const uint32_t fps : {60u, 120u, 121u, 144u, 240u}) {
      Limits limit = observed; limit.maximumMacroblocksPerSecond = stated;
      require(pictureFits(limit, 1920, 1080, fps) == !aboveStatedRate(stated, 1920, 1080, fps), "aboveStatedRate and pictureFits disagree on the same figure");
    }
    const std::vector<uint8_t> key{0,0,0,1,0x67,0x42,0x00,0x1e,0,0,1,0x68,0xc0,0,0,0,1,0x65,0x88};
    const auto first = inspectAnnexB(key, 1024);
    require(first.valid && first.idr && first.sps && first.pps && first.spsProfile == 66 && first.spsLevel == 30, "SPS/PPS IDR access unit or actual profile/level rejected");
    require(!inspectAnnexB(key, key.size() - 1).valid, "Oversized packet ignored its negotiated wire bound");
    for (const auto& invalid : std::vector<std::vector<uint8_t>>{{}, {1,2,3,4}, {0,0,1}, {0,0,1,0x65}, {0,0,1,0xe5,0x80}, {0,0,1,0x65,0x88,0,0,1}})
      require(!inspectAnnexB(invalid, 1024).valid, "Malformed AnnexB output accepted");
    const std::vector<uint8_t> predicted{0,0,1,0x41,0x80};
    const auto next = inspectAnnexB(predicted, 1024);
    require(next.valid && !next.idr && !next.sps && !next.pps, "Ordinary predicted access unit misclassified");
    // AMD: the level is chosen from the opening rate; a later higher target runs at the level's limit on the GPU.
    {
      namespace amf = host::gpu::amf_detail;
      const auto full = amf::selectLevel(1920, 1080, 60, 20000000, 20000000 / 60, 52), small = amf::selectLevel(1280, 720, 60, 20000000, 20000000 / 60, 52);
      require(full && full->value == 42 && full->bitrate == 50000000 && small && small->value == 32 && small->bitrate == 20000000, "The opening level of an automatic rate changed");
      require(amf::levelBoundedRate(30000000, *full, 100000000) == 30000000, "A target within the level did not run as asked");
      require(amf::levelBoundedRate(80000000, *full, 100000000) == 50000000 && amf::levelBoundedRate(25000000, *small, 100000000) == 20000000, "A target above the opening level left the GPU instead of running at the level's limit");
      require(amf::levelBoundedRate(80000000, *full, 40000000) == 40000000, "A target above the GPU's reported maximum was not held at it");
      // The encoder opens with room for half its pictures, each with twice the bits; 1920x1080 had it already.
      const auto opens = [](uint32_t width, uint32_t height, uint32_t fps, uint64_t bitrate, int64_t maximum = 52) { const auto found = amf::openingLevel(width, height, fps, bitrate, maximum); return found ? found->value : 0; };
      require(opens(1280, 720, 60, 20000000) == 41 && opens(1920, 1080, 60, 20000000) == 42 && opens(1280, 720, 30, 20000000) == 32 && opens(1920, 1080, 30, 8000000) == 40, "The level an encoder opens at");
      for (const auto& [width, height] : {std::pair{1280u, 720u}, {1600u, 900u}, {1920u, 1080u}, {2560u, 1440u}, {3840u, 2160u}}) for (const uint32_t fps : {30u, 45u, 60u}) for (const uint64_t bitrate : {500000u, 8000000u, 20000000u, 50000000u}) {
        const auto level = amf::openingLevel(width, height, fps, bitrate, 52); require(level && amf::levelBoundedRate(amf::toldRate(bitrate, fps, 30), *level, UINT64_MAX) == amf::toldRate(bitrate, fps, 30), "A picture has less than its share at 30 a second");
      }
      require(opens(1280, 720, 60, 20000000, 32) == 32 && opens(1920, 1080, 60, 100000000, 42) == 42 && !opens(1920, 1080, 0, 20000000), "A card whose highest level has no such room is asked for that one");
    }
    // amf-open-v1: what this process has learned of a card (CardMemory).
    {
      using Memory = host::gpu::amf_detail::CardMemory; using Why = Memory::Why; const auto site = [](const std::optional<Why>& why) { return why ? why->site : 0u; };
      Memory memory; require(!memory.held(1, 320, 192) && memory.textures(1), "A card nothing is known of");
      memory.failed(1, 320, 192, {38, 206, 1}); require(site(memory.held(1, 320, 192)) == 206 && !memory.held(1, 1920, 1080) && !memory.held(2, 320, 192), "One size says nothing of another, nor of another card");
      memory.failed(1, 320, 192, {38, 205, 1}); require(!memory.held(1, 1920, 1080) && site(memory.held(1, 320, 192)) == 206, "The same size twice was taken for two, or its first reason was lost");
      memory.failed(1, 1920, 1080, {37, 203, 2}); require(site(memory.held(1, 1280, 720)) == 203 && site(memory.held(1, 320, 192)) == 206, "Two sizes do not say it of the card");
      memory.gave(1); require(!memory.held(1, 320, 192), "A card that gave a picture is still held not to open"); memory.failed(1, 320, 192, {38, 206, 1}); memory.failed(1, 640, 360, {38, 206, 1}); require(!memory.held(1, 320, 192) && !memory.silent(1, {41, 210, 0}, false) && !memory.held(1, 320, 192), "A card that works was given up for good");
      for (uint32_t n = 0; n < 40; ++n) memory.failed(3, 1000 + n, 700, {37, 206, 1}, true); require(!memory.held(3, 320, 180) && !memory.held(3, 1000, 700) && memory.held(3, 1039, 700), "A rate that is too high was said of the card, or the list grows without end");
      require(!memory.silent(4, {41, 210, 0}, true) && !memory.textures(4) && !memory.held(4, 320, 180), "Textures that give nothing ended the card"); require(memory.silent(4, {41, 210, 0}, false) && site(memory.held(4, 1, 1)) == 210, "A card that gives nothing for bytes either");
      memory.failed(6, 320, 192, {38, 206, 1}); memory.forget(6); memory.forget(4); memory.forget(1); memory.forget(7); memory.failed(1, 320, 192, {38, 206, 1});
      require(!memory.held(6, 320, 192) && !memory.held(4, 1, 1) && memory.textures(4) && !memory.held(1, 320, 192) && memory.held(3, 1039, 700), "A driver reset left what a card answered, took what another did, or a card that works for one that never did");
      require(!memory.silent(5, {41, 210, 0}, true), "Textures first"); memory.gave(5); require(!memory.textures(5) && !memory.held(5, 320, 180) && memory.textures(1), "A card that works with bytes alone had its textures tried again");
    }
    // amf-open-v1: the largest picture, four shares of the target and no less than an IDR of the size takes at the highest QP.
    {
      using host::gpu::amf_detail::largestPicture; constexpr uint64_t least = host::gpu::amf_detail::leastBitsPerMacroblock, most = 30000000;
      require(largestPicture(133333, 1920, 1080, most) == 533332 && largestPicture(1000, 1920, 1080, most) == 8160 * least && largestPicture(1000, 3840, 2160, most) == 32400 * least && largestPicture(1000, 320, 180, most) == std::max<uint64_t>(4000, 240 * least) && largestPicture(most, 320, 180, most) == most, "The largest picture");
    }
    // amf-rate-v1: 120 a second up to 2560x1440, 90 on a whole Galaxy Tab, 60 above it.
    for (const auto& [width, height, most] : {std::tuple{320, 192, 120}, {1264, 760, 120}, {1920, 1080, 120}, {2644, 1340, 120}, {2560, 1440, 120}, {2560, 1600, 90}, {2960, 1848, 90}, {3440, 1440, 90}, {3840, 2160, 60}, {5120, 1440, 60}, {7680, 4320, 60}})
      require(host::gpu::amf_detail::askedRate(uint64_t(width), uint64_t(height)) == most, "An AMD card is asked for another rate than its size allows");
    // amf-open-v1: a card that does not say its highest level, or says one below the pictures a second, is asked all the same.
    {
      namespace amf = host::gpu::amf_detail;
      const auto level = [](uint32_t width, uint32_t height, uint32_t fps, int64_t maximum) { const auto found = amf::selectLevel(width, height, fps, 20000000, 20000000 / fps, maximum); return found ? found->value : 0; };
      for (const int64_t unsaid : {int64_t(0), int64_t(-1), int64_t(255), INT64_MAX}) require(level(1920, 1080, 60, unsaid) == 42 && level(3840, 2160, 60, unsaid) == 52, "A highest level that is not known gave the card up");
      require(level(1920, 1080, 240, 42) == 42 && level(3840, 2160, 120, 52) == 52, "A rate above the card's highest level was refused before the card was asked");
      require(level(3840, 2160, 60, 42) == 0 && level(8192, 4320, 30, 52) == 0, "A picture no level of the card holds was let through");
    }
    // What an answer to a setting means.
    {
      using namespace host::gpu::amf_detail;
      for (const int result : {1, resultDenied, resultInvalid, resultRange, resultNoInterface, resultNotImplemented, resultNotSupported, resultNotFound}) {
        require(verdict(Need::may, result, Holds::unknown) == Verdict::without && verdict(Need::may, result, Holds::other) == Verdict::without, "A setting the stream can do without gave the card up");
        require(verdict(Need::must, result, Holds::unknown) == Verdict::giveUp && verdict(Need::must, result, Holds::other) == Verdict::giveUp, "A setting the stream needs was gone on without");
        require(verdict(Need::never, result, Holds::other) == Verdict::giveUp && verdict(Need::never, result, Holds::unknown) == (unknownToRuntime(result) ? Verdict::without : Verdict::giveUp), "What the encoder must not do was left to chance");
        for (const auto need : {Need::must, Need::never, Need::may}) require(verdict(need, result, Holds::asked) == Verdict::taken, "A refused setting that stands right already");
      }
      for (const auto need : {Need::must, Need::never, Need::may}) require(verdict(need, 0, Holds::asked) == Verdict::taken && verdict(need, 0, Holds::unknown) == Verdict::taken, "A taken setting");
      require(verdict(Need::must, 0, Holds::other) == Verdict::giveUp && verdict(Need::may, 0, Holds::other) == Verdict::without, "Taken, and another value is held");
      require(endsEverything(resultMemory) && endsEverything(resultNoDevice) && endsEverything(resultDirectX) && !endsEverything(1) && !endsEverything(resultNotFound), "Which answers end everything");
      require(askRecord(Ask::rateControl, resultNotSupported) == 4410 && askRecord(Ask::profileLevel, 0) == 100 && askRecord(Ask::usage, -5) == 3199, "The number in the record");
      uint32_t bits = 0; for (uint8_t ask = 1; ask <= 31; ++ask) { require(askBit(Ask(ask)) && !(bits & askBit(Ask(ask))), "Two settings share a bit"); bits |= askBit(Ask(ask)); }
      require(!askBit(Ask::none) && !askBit(Ask::profile) && !askBit(Ask::capabilities), "A setting the stream needs has a bit among the others");
      require(toldRate(8000000, 60, 30) == 16000000 && toldRate(8000000, 60, 60) == 8000000 && toldRate(8000000, 60, 0) == 8000000 && toldRate(8000000, 60, 144) == 8000000, "The target told at a lower pace");
    }
    // What the SPS says, and its colours put right.
    {
      using namespace host::gpu::amf_detail;
      const auto said = [](const std::vector<uint8_t>& unit) { const auto place = findSps(unit); return place ? readSps(place->payload) : std::nullopt; };
      const auto plain = said(spsUnit({}));
      require(plain && plain->profile == 66 && plain->level == 42 && plain->references == 1 && plain->countType == 2 && plain->progressive && plain->width == 1920 && plain->height == 1080 && plain->matrix == 6 && !plain->fullRange && plain->reorder == 0u && coloursAsCoded(*plain), "A plain SPS was misread");
      require(openingFacts(*plain, factLiveRate) == (42u | 1u << 8 | 2u << 12 | factLiveRate), "The facts of it");
      Wanted other; other.width = 320; other.height = 180; other.countType = 0; other.references = 4; other.described = false; const auto bare = said(spsUnit(other));
      require(bare && bare->width == 320 && bare->height == 180 && bare->countType == 0 && bare->references == 4 && !bare->matrixBit && coloursAsCoded(*bare) && !describedAsCoded(spsUnit(other)), "An SPS that says no colours");
      Wanted fields; fields.interlaced = true; const auto interlaced = said(spsUnit(fields)); require(interlaced && !interlaced->progressive && interlaced->width == 1920 && interlaced->height == 1080, "An interlaced SPS");
      for (const bool full : {false, true}) for (const uint32_t matrix : {0u, 1u, 2u, 5u, 6u, 9u}) for (const bool colours : {false, true}) for (const bool hrd : {false, true}) {
        Wanted want; want.full = full; want.matrix = matrix; want.colours = colours; want.hrd = hrd; const auto unit = spsUnit(want); const auto before = said(unit);
        require(before && before->fullRange == full && before->matrix == (colours ? matrix : 2), "The colours an SPS says");
        const auto after = describedAsCoded(unit); require(after.has_value(), "An SPS that says colours cannot be corrected"); const auto right = said(*after);
        require(right && coloursAsCoded(*right) && right->width == 1920 && right->height == 1080 && right->level == 42 && right->references == 1 && right->reorder == before->reorder, "A corrected SPS says something else besides");
        const auto checked = inspectAnnexB(*after, 1024); require(checked.valid && checked.idr && checked.sps && checked.pps && checked.spsProfile == 66, "A corrected access unit is broken");
        require(std::equal(unit.end() - 14, unit.end(), after->end() - 14), "A corrected SPS changed what follows it");
        if (coloursAsCoded(*before) && matrix == 6) require(!colours || *after == unit, "An SPS that is right came out otherwise");
      }
      // Cut short or damaged, it is refused or read, and never beyond its end.
      const auto whole = findSps(spsUnit({}))->payload; size_t read = 0;
      for (size_t length = 0; length <= whole.size(); ++length) if (const auto part = readSps(std::span(whole).first(length))) { ++read; require(part->width <= 65536 && part->height <= 65536, "A cut SPS"); }
      for (size_t at = 0; at < whole.size() * 8; ++at) { auto damaged = whole; damaged[at / 8] ^= uint8_t(128 >> at % 8); if (const auto part = readSps(damaged)) { ++read; require(part->width && part->height && part->rangeBit < whole.size() * 8 && part->matrixBit + 8 <= whole.size() * 8, "A damaged SPS"); } }
      require(read > 0 && !findSps(std::vector<uint8_t>{0, 0, 1, 0x65, 0x88}), "Nothing of a damaged SPS could be read");
    }
    std::cout << "{\"kind\":\"gpu-h264-policy\",\"checks\":" << checks << ",\"actualGpu\":false,\"actualEncoder\":false,\"passed\":true}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
