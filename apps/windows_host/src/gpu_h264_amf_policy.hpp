#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

// Checked representation/admission only. These helpers cannot establish that
// an AMD device, driver, encoder, output frame or installed session worked.
namespace host::gpu::amf_detail {
struct Timing { int64_t pts = 0, duration = 0; };
inline constexpr std::optional<Timing> timing(uint64_t ptsUs, uint32_t fps, bool havePrevious, uint64_t previousUs) {
  if (!fps || fps > 240 || ptsUs > uint64_t(INT64_MAX) / 10 || (havePrevious && ptsUs <= previousUs)) return {};
  return Timing{int64_t(ptsUs * 10), int64_t(10000000 / fps)}; // AMF uses100ns, media uses microseconds.
}
inline constexpr std::optional<uint64_t> macroblocksPerSecond(uint32_t width, uint32_t height, uint32_t fps) {
  if (!width || !height || !fps || (width & 1) || (height & 1)) return {};
  const uint64_t blocks = ((uint64_t(width) + 15) / 16) * ((uint64_t(height) + 15) / 16);
  if (blocks > UINT64_MAX / fps) return {};
  return blocks * fps;
}
// H.264 Annex A limits, cross-checked with the project's pinned GPLv2-or-later
// x264 b35605a common/tables.c (x264_levels) and encoder/set.c. Numeric limits
// are Baseline/Main, without High-profile bitrate multipliers. AMF has no 1b
// enumerator. Our encoder asks for progressive, one reference, no B, no LTR
// and one temporal layer; its actual driver/output still decide.
struct Level { int64_t value; uint64_t macroblocksPerSecond, macroblocksPerFrame, bitrate, cpb; };
inline constexpr Level levels[] = {
  {10,1485,99,64000,175000}, {11,3000,396,192000,500000},
  {12,6000,396,384000,1000000}, {13,11880,396,768000,2000000},
  {20,11880,396,2000000,2000000}, {21,19800,792,4000000,4000000},
  {22,20250,1620,4000000,4000000}, {30,40500,1620,10000000,10000000},
  {31,108000,3600,14000000,14000000}, {32,216000,5120,20000000,20000000},
  {40,245760,8192,20000000,25000000}, {41,245760,8192,50000000,62500000},
  {42,522240,8704,50000000,62500000}, {50,589824,22080,135000000,135000000},
  {51,983040,36864,240000000,240000000}, {52,2073600,36864,240000000,240000000},
  {60,4177920,139264,240000000,240000000}, {61,8355840,139264,480000000,480000000},
  {62,16711680,139264,800000000,800000000}
};
inline constexpr std::optional<Level> levelOf(int64_t value) {
  for (const auto& level : levels) if (level.value == value) return level;
  return {};
}
// The level asked for: the lowest that holds the picture, its rate and its bitrate. `reportedMaximum` is the card's own
// word; a value that is no level is "not known" and bounds nothing. Above the card's maximum only for the pictures a
// second or the bitrate, the maximum itself is asked: whether the card codes that rate it says when it is opened (as
// encoder-rate-v1 has it for the macroblock figure a driver states), and levelBoundedRate holds the bitrate.
// Nothing: no level, or none the card has, holds a picture of this size.
inline constexpr std::optional<Level> selectLevel(uint32_t width, uint32_t height, uint32_t fps,
    uint64_t bitrate, uint64_t vbv, int64_t reportedMaximum) {
  const bool knownMaximum = levelOf(reportedMaximum).has_value();
  const auto rate = macroblocksPerSecond(width, height, fps);
  if (!rate || !bitrate || !vbv) return {};
  const uint64_t columns = (uint64_t(width) + 15) / 16, rows = (uint64_t(height) + 15) / 16;
  std::optional<Level> highest;
  for (const auto& level : levels) {
    if (knownMaximum && level.value > reportedMaximum) break;
    if (columns * rows > level.macroblocksPerFrame || columns * columns > level.macroblocksPerFrame * 8 ||
        rows * rows > level.macroblocksPerFrame * 8) continue;
    highest = level;
    if (*rate <= level.macroblocksPerSecond && bitrate <= level.bitrate && vbv <= level.cpb) return level;
  }
  return highest;
}
// A picture's share of the bits is the target over the rate the encoder was opened at. While the capture paces fewer
// pictures a second (EncoderImplementation::setFrameRate) the target told is higher by that much, so that each picture's
// share, and what is sent in a second, is that of `target` at `paced`; no new SPS and no IDR come of it.
inline constexpr uint64_t toldRate(uint64_t target, uint32_t fps, uint32_t paced) { return paced && paced < fps ? target * fps / paced : target; }
// The level an encoder is opened at. It bounds the target told for as long as the encoder lives, and that one is higher
// at a lower pace (toldRate): chosen from the opening rate alone, 20 Mbps at 1280x720 and 60 a second was level 3.2, whose
// 20 Mbps left each picture at 30 a second half of its share. So there is room for the lowest pace that follows a narrow
// path (path_frame_rate.hpp, pathFrameLowest). NVENC needs none: it is told the pace itself and chooses its own level.
inline constexpr uint32_t lowestPace = 30;
inline constexpr std::optional<Level> openingLevel(uint32_t width, uint32_t height, uint32_t fps, uint64_t bitrate, int64_t reportedMaximum) {
  if (!fps) return {};
  const uint64_t most = toldRate(bitrate, fps, lowestPace);
  return selectLevel(width, height, fps, most, std::max<uint64_t>(1, most / fps), reportedMaximum);
}
// The rate a target runs at on an encoder opened at `level` (openingLevel): the level's limit (Annex A MaxBR; the
// one-frame VBV stays far under its CPB) and the GPU's reported maximum bound it. A target above them runs at that
// bound on this GPU. Refusing it moved the stream to the CPU encoder for the rest of the session: an automatic rate
// opens at 20 Mbps, which at 1920x1080 60 fps is level 4.2 and at 1280x720 60 fps level 4.1, both with a 50 Mbps limit.
inline constexpr uint64_t levelBoundedRate(uint64_t target, const Level& level, uint64_t gpuMaximum) {
  return std::min(target, std::min(level.bitrate, gpuMaximum));
}
// amf-open-v1. Until 2026-12 this encoder gave the card up as soon as the driver refused one of some fifty settings, or
// held it in another type, and the record did not say which: on the owner's two Radeon 780M PCs it never opened once.
// Every setting has a number here that never changes its meaning, and the Host's records name it: a refusal that gave the
// card up is hostAction 255 (encoder_gpu_failure.hpp, the amf sites) with win32 = number * 100 + AMF_RESULT (0: taken, but
// another value is held), and what an encoder that opened went on without is in its hostAction 254 row (EncoderOpening).
// What a setting is for, its range and its order: AMD's "AMF Video Encode API" and VideoEncoderVCE.h
// (https://github.com/GPUOpen-LibrariesAndSDKs/AMF). No AMD card was there to try any of this on.
enum class Ask : uint8_t {
  none = 0,
  // 1-32: bit number - 1 of EncoderOpening::refused.
  profileLevel = 1, referenceFrames = 2, longTermFrames = 3, temporalLayers = 4, consecutiveBPictures = 5,
  qualityPreset = 6, lowLatency = 7, preEncode = 8, smartAccess = 9, fillerData = 10, adaptiveQuantization = 11,
  enforceHrd = 12, entropyCoding = 13, headerSpacing = 14, intraRefresh = 15, outputMode = 16, queryTimeout = 17,
  inputProfile = 18, outputProfile = 19, inputPrimaries = 20, outputPrimaries = 21, inputTransfer = 22, outputTransfer = 23,
  fullRange = 24, peakBitrate = 25, vbvBuffer = 26, maximumPicture = 27, bPictures = 28, skipFrames = 29, preAnalysis = 30,
  usage = 31,
  // The stream is not the one asked for without these.
  profile = 41, frameSize = 42, frameRate = 43, rateControl = 44, targetBitrate = 45, idrPeriod = 46,
  // Put on a picture: its type, and the parameter sets before an IDR.
  pictureType = 47, insertSps = 48, insertPps = 49,
  // What the card says of itself.
  capabilities = 50, hardware = 51, pictureSize = 52, nv12 = 53, dx11 = 54, baseline = 55, level = 56,
};
// must: given up without it. never: something this encoder must not do; a runtime that does not know the setting does not
// do it either. may: better with it, and the stream is right without it.
enum class Need : uint8_t { must, never, may };
// What GetProperty says after the setting was asked for. unknown: not readable, or in a form that cannot be compared.
enum class Holds : uint8_t { asked, other, unknown };
enum class Verdict : uint8_t { taken, without, giveUp };
// AMF_RESULT by number (AMF's headers stay in gpu_h264_amf.cpp, which checks these).
inline constexpr int resultDenied = 3, resultInvalid = 4, resultRange = 5, resultMemory = 6, resultNoInterface = 8, resultNotImplemented = 9,
  resultNotSupported = 10, resultNotFound = 11, resultNoDevice = 17, resultDirectX = 18;
// The runtime does not have the setting at all. Not the same as a value it will not take (INVALID_ARG, OUT_OF_RANGE) or one
// that cannot be written now (ACCESS_DENIED): those settings exist and stand at something.
inline constexpr bool unknownToRuntime(int result) {
  return result == resultNotFound || result == resultNotSupported || result == resultNotImplemented || result == resultNoInterface;
}
// No answer about the setting: the machine is out of memory or the card is gone. Nothing is gone on without then.
inline constexpr bool endsEverything(int result) { return result == resultMemory || result == resultNoDevice || result == resultDirectX; }
inline constexpr Verdict verdict(Need need, int result, Holds holds) {
  if (holds == Holds::asked) return Verdict::taken;  // also where writing was refused: it stands at that value already
  if (holds == Holds::other) return need == Need::may ? Verdict::without : Verdict::giveUp;
  if (!result) return Verdict::taken;  // taken and not readable: nothing speaks against it, and every picture is checked
  if (need == Need::never && unknownToRuntime(result)) return Verdict::without;
  return need == Need::may ? Verdict::without : Verdict::giveUp;
}
inline constexpr uint32_t askRecord(Ask ask, int result) { return uint32_t(ask) * 100 + uint32_t(result < 0 || result > 99 ? 99 : result); }
inline constexpr uint32_t askBit(Ask ask) { return uint8_t(ask) >= 1 && uint8_t(ask) <= 32 ? 1u << (uint8_t(ask) - 1) : 0; }
// Why an output was not taken (hostAction 255 stage 211, win32).
enum class OutputFault : uint32_t {
  timestamp = 1, size = 2, pictureType = 3, stream = 4, notIdr = 5, profile = 6, headers = 7, dimensions = 8, additional = 9,
  delayed = 10, interlaced = 11, memory = 12,
};
// The first picture opens the card's engine, later ones find it running. Not measured on an AMD card: the deadline of the
// other encoders, and twice that once.
inline constexpr int64_t outputDeadlineMs(bool first) { return first ? 500 : 250; }

// What a sequence parameter set (H.264 7.3.2.1.1, E.1.1) says of the stream, read from its own bits: the truth about what
// the encoder does, whatever its properties say. Only the profiles without chroma syntax (Baseline, Main, Extended).
struct Sps {
  uint8_t profile = 0, level = 0, references = 0, countType = 0;
  bool progressive = false;
  uint32_t width = 0, height = 0;
  // The colour words, where there are any: their bit in the payload (0: not there), and what a picture is where nothing is said.
  size_t rangeBit = 0, matrixBit = 0;
  bool fullRange = false;
  uint8_t matrix = 2;
  std::optional<uint32_t> reorder;  // max_num_reorder_frames, where it is said
};
class BitReader {
 public:
  explicit BitReader(std::span<const uint8_t> bytes) : bytes_(bytes) {}
  uint32_t bits(int count) {
    uint32_t value = 0;
    for (int i = 0; i < count; ++i) { if (at_ >= bytes_.size() * 8) { bad_ = true; return 0; } value = value << 1 | (bytes_[at_ / 8] >> (7 - at_ % 8) & 1u); ++at_; }
    return value;
  }
  uint32_t ue() { int zeros = 0; while (!bits(1)) if (bad_ || ++zeros > 31) { bad_ = true; return 0; } return (1u << zeros) - 1 + bits(zeros); }
  size_t at() const { return at_; }
  bool bad() const { return bad_; }
 private:
  std::span<const uint8_t> bytes_; size_t at_ = 0; bool bad_ = false;
};
// `payload`: the SPS without its NAL header byte and without emulation prevention bytes. Nothing: not such an SPS.
inline std::optional<Sps> readSps(std::span<const uint8_t> payload) {
  BitReader in(payload); Sps sps;
  sps.profile = uint8_t(in.bits(8)); in.bits(8); sps.level = uint8_t(in.bits(8));
  if (sps.profile != 66 && sps.profile != 77 && sps.profile != 88) return {};
  in.ue(); in.ue(); sps.countType = uint8_t(std::min<uint32_t>(in.ue(), 3));
  if (sps.countType == 0) in.ue();
  else if (sps.countType == 1) { in.bits(1); in.ue(); in.ue(); const auto cycle = in.ue(); for (uint32_t i = 0; i < cycle && !in.bad(); ++i) in.ue(); }
  else if (sps.countType == 3) return {};
  sps.references = uint8_t(std::min<uint32_t>(in.ue(), 255)); in.bits(1);
  const uint64_t columns = uint64_t(in.ue()) + 1, units = uint64_t(in.ue()) + 1;
  sps.progressive = in.bits(1) != 0; if (!sps.progressive) in.bits(1);
  in.bits(1);
  const uint64_t rows = units * (sps.progressive ? 1 : 2), cropRow = sps.progressive ? 2 : 4;
  uint64_t cropX = 0, cropY = 0;
  if (in.bits(1)) { cropX = uint64_t(in.ue()) + in.ue(); cropY = uint64_t(in.ue()) + in.ue(); }
  const bool described = in.bits(1) != 0;
  if (in.bad() || columns > 4096 || rows > 4096 || cropX * 2 >= columns * 16 || cropY * cropRow >= rows * 16) return {};
  sps.width = uint32_t(columns * 16 - cropX * 2); sps.height = uint32_t(rows * 16 - cropY * cropRow);
  if (!described) return sps;
  // The usability information is optional: cut short, nothing of it is taken as said.
  const Sps plain = sps;
  if (in.bits(1) && in.bits(8) == 255) in.bits(32);
  if (in.bits(1)) in.bits(1);
  if (in.bits(1)) {
    in.bits(3); sps.rangeBit = in.at(); sps.fullRange = in.bits(1) != 0;
    if (in.bits(1)) { in.bits(16); sps.matrixBit = in.at(); sps.matrix = uint8_t(in.bits(8)); }
  }
  if (in.bits(1)) { in.ue(); in.ue(); }
  if (in.bits(1)) { in.bits(32); in.bits(32); in.bits(1); }
  bool rates = false;
  for (int kind = 0; kind < 2; ++kind) if (in.bits(1)) {
    rates = true; const auto count = in.ue(); in.bits(8);
    for (uint32_t i = 0; i <= count && i < 32 && !in.bad(); ++i) { in.ue(); in.ue(); in.bits(1); }
    in.bits(20);
  }
  if (rates) in.bits(1);
  in.bits(1);
  if (in.bits(1)) { in.bits(1); in.ue(); in.ue(); in.ue(); in.ue(); sps.reorder = in.ue(); in.ue(); }
  return in.bad() ? plain : sps;
}
// The first SPS of an access unit: where its bytes lie (after the NAL header byte, up to the next start code), and its payload.
struct SpsPlace { size_t begin = 0, end = 0; std::vector<uint8_t> payload; };
inline std::optional<SpsPlace> findSps(std::span<const uint8_t> unit) {
  for (size_t i = 0; i + 3 < unit.size(); ++i) {
    if (unit[i] || unit[i + 1] || unit[i + 2] != 1 || (unit[i + 3] & 31) != 7) continue;
    SpsPlace place; place.begin = place.end = i + 4; int zeros = 0;
    for (size_t at = place.begin; at < unit.size(); ++at) {
      if (at + 2 < unit.size() && !unit[at] && !unit[at + 1] && unit[at + 2] <= 1) break;
      place.end = at + 1;
      if (zeros >= 2 && unit[at] == 3) { zeros = 0; continue; }
      place.payload.push_back(unit[at]); zeros = unit[at] ? 0 : zeros + 1;
    }
    return place;
  }
  return {};
}
// Whether the picture's colours are what the SPS says: the Host's pictures are BT.601 limited, and the clients decode them as
// that or as the SPS has it (an Android decoder that draws by itself). 2: nothing said, 5 and 6: BT.601.
inline constexpr bool coloursAsCoded(const Sps& sps) { return !sps.fullRange && (sps.matrix == 2 || sps.matrix == 5 || sps.matrix == 6); }
// The same access unit with an SPS that says BT.601 limited, for a driver that took another colour description than the one
// it was given (or none of it). Two words are written over, nothing moves. Nothing: no such words there.
inline std::optional<std::vector<uint8_t>> describedAsCoded(std::span<const uint8_t> unit) {
  auto place = findSps(unit); if (!place) return {};
  const auto sps = readSps(place->payload); if (!sps || (!sps->rangeBit && !sps->matrixBit)) return {};
  const auto write = [&](size_t at, int count, uint32_t value) {
    for (int i = 0; i < count; ++i, ++at) { const uint8_t bit = uint8_t(128u >> (at % 8)); auto& byte = place->payload[at / 8]; byte = value >> (count - 1 - i) & 1u ? uint8_t(byte | bit) : uint8_t(byte & ~bit); }
  };
  if (sps->rangeBit) write(sps->rangeBit, 1, 0);
  if (sps->matrixBit) write(sps->matrixBit, 8, 6);
  std::vector<uint8_t> out(unit.begin(), unit.begin() + ptrdiff_t(place->begin)); int zeros = 0;
  for (const uint8_t byte : place->payload) { if (zeros >= 2 && byte <= 3) { out.push_back(3); zeros = 0; } out.push_back(byte); zeros = byte ? 0 : zeros + 1; }
  out.insert(out.end(), unit.begin() + ptrdiff_t(place->end), unit.end());
  return out;
}
// What the encoder turned out to be (hostAction 254, win32): level_idc of its SPS in bits 0-7, its reference frames in 8-11
// (15: or more), pic_order_cnt_type in 12-13 (2: no picture can be held back to be put in order), and
inline constexpr uint32_t factTexture = 1u << 16,  // takes the capture's pictures on the card, no copy through memory
  factLiveRate = 1u << 17,      // the driver says the target can be changed while it runs
  factLiveBuffer = 1u << 18,    // and the buffer with it
  factRateStated = 1u << 19,    // the driver states a macroblock rate (EncoderHardwareInfo::statedMacroblockRate)
  factOtherUsage = 1u << 20,    // opened for low latency, not for ultra low latency (Ask::usage)
  factOwnHeaders = 1u << 21,    // the parameter sets before the IDR were put there by the Host
  factOwnColours = 1u << 22,    // the SPS said other colours and was corrected
  factColoursSaid = 1u << 23,   // the SPS says which colours these are
  factNeededOnly = 1u << 24;    // opened only after every setting was left away that the stream can do without
inline constexpr uint32_t openingFacts(const Sps& sps, uint32_t flags) {
  return uint32_t(sps.level) | uint32_t(std::min<uint8_t>(sps.references, 15)) << 8 | uint32_t(sps.countType & 3) << 12 | flags;
}
// amf-rate-v1: the most pictures a second an AMD card is asked for. That it opens at a rate does not say that it keeps up, so
// the records of real ones decided (hostAction 200 stage 265; two Radeon 780M, 25 encoders on 2027-01-01 and 02, all at 60 a
// second): a picture took 2.2 to 2.5 ms at 1264x760, 2.9 to 3.7 at 1580x952, 3.4 to 4.1 at 1920x1080 and 6.9 to 7.2 at
// 2960x1848. That is 1.3 ms and 1.05 more for each million pixels. A rate is asked for where this leaves a third of every
// picture's time free, for a game beside it made them up to 1.4 times as long. Until Host 1.1.127 it was 60 at every size.
// A card that does not keep up all the same is led down as every other one (the load of two windows, agent.hpp).
inline constexpr int highestRate = 120;
inline constexpr int askedRate(uint64_t width, uint64_t height) {
  const uint64_t pixels = width * height;
  return pixels <= 3700000 ? highestRate : pixels <= 5500000 ? 90 : 60;
}
// The most one picture may have (MAX_AU_SIZE), in bits: four shares of the target, and never less than an IDR of this size
// takes at the highest QP, or the encoder is asked for what no stream of H.264 is. That is 8 bits for each macroblock,
// from the syntax of an I slice in CAVLC (ITU-T H.264 7.3.5, tables 7-11 and 9-5): 3 or 5 for the type of an Intra 16x16
// block with no coefficient, 1 each for the chroma mode, the QP and the empty token; 49 to 65 kbit at 1920x1080. x264 takes
// 6.04 for a picture of one colour at QP 51 (gpu_h264_amf_test.cpp), and 83 for a page full of text: such a page is above
// four shares below some 10 Mbps at 60 a second, and the limit, which this card may exceed, then only says "as small as it goes".
inline constexpr uint64_t leastBitsPerMacroblock = 8;
inline constexpr uint64_t largestPicture(uint64_t share, uint32_t width, uint32_t height, uint64_t most) {
  const uint64_t blocks = ((uint64_t(width) + 15) / 16) * ((uint64_t(height) + 15) / 16);
  return std::min(std::max(share * 4, blocks * leastBitsPerMacroblock), most);
}
// What this process has learned of the encoders that have not given a picture yet, by adapter LUID: what was answered once
// is not asked again by every stream, every resize and the encoder opened ahead (warmGpuEncoder). A card that does not open
// is asked for nothing more at the same picture size, and once two sizes have failed at no size: one alone may be the
// size's doing (the one opened ahead is 320x192), and a rate above the card's own figure always is. A first picture that
// never came holds at once, for it stood the stream for the whole deadline; one that was the capture's own texture is first
// asked for as bytes, on the encoder's own device, which is what a retry does and may be all that was wrong. The card's
// first picture ends all of it: such a card works, and a later failure is the moment's (encoder_gpu_retry.hpp).
class CardMemory {
 public:
  struct Why { uint32_t code = 0, site = 0, native = 0; };
  // Why the card is not asked for this picture; nothing: it is.
  std::optional<Why> held(uint64_t luid, uint32_t width, uint32_t height) const {
    const auto* card = find(luid); if (!card || card->works) return {};
    if (card->silent) return card->silent;
    int sizes = 0; std::optional<Why> last;
    for (const auto& one : card->failed) { if (one.width == width && one.height == height) return one.why; if (!one.rate) { ++sizes; last = one.why; } }
    return sizes >= 2 ? last : std::nullopt;
  }
  void failed(uint64_t luid, uint32_t width, uint32_t height, const Why& why, bool rate = false) {
    auto& card = at(luid); if (card.works || held(luid, width, height)) return;
    if (card.failed.size() >= 16) card.failed.erase(card.failed.begin());
    card.failed.push_back({width, height, why, rate});
  }
  // A first picture that never came, given as a texture or as bytes. True: this card is not asked again.
  bool silent(uint64_t luid, const Why& why, bool texture) {
    auto& card = at(luid); if (card.works) return false;
    if (texture && card.textures) { card.textures = false; return false; }
    card.silent = why; return true;
  }
  void gave(uint64_t luid) { auto& card = at(luid); card.works = true; card.silent.reset(); card.failed.clear(); }
  // Its driver was started anew (Encoder::renewDevice): what it answered before says nothing of it now.
  void forget(uint64_t luid) { std::erase_if(cards_, [&](const Card& card) { return card.luid == luid && !card.works; }); }
  // Whether the capture's textures are still to be tried on it.
  bool textures(uint64_t luid) const { const auto* card = find(luid); return !card || card->textures; }
 private:
  struct Failed { uint32_t width, height; Why why; bool rate; };
  struct Card { uint64_t luid = 0; bool works = false, textures = true; std::optional<Why> silent; std::vector<Failed> failed; };
  const Card* find(uint64_t luid) const { for (const auto& card : cards_) if (card.luid == luid) return &card; return nullptr; }
  Card& at(uint64_t luid) { for (auto& card : cards_) if (card.luid == luid) return card; cards_.push_back({luid, false, true, {}, {}}); return cards_.back(); }
  std::vector<Card> cards_;
};
struct PlaneLayout { size_t pitch = 0, rows = 0, bytes = 0; };
inline constexpr std::optional<PlaneLayout> planeLayout(uint32_t pixels, uint32_t rows, uint32_t pixelBytes,
    int32_t actualPixels, int32_t actualRows, int32_t actualPixelBytes,
    int32_t offsetX, int32_t offsetY, int32_t pitch, int32_t verticalPitch) {
  if (!pixels || !rows || !pixelBytes || actualPixels <= 0 || actualRows <= 0 ||
      uint32_t(actualPixels) < pixels || uint32_t(actualRows) < rows || actualPixelBytes <= 0 || uint32_t(actualPixelBytes) != pixelBytes ||
      offsetX || offsetY || pitch <= 0 || verticalPitch <= 0 || uint32_t(verticalPitch) < rows ||
      uint64_t(pitch) < uint64_t(pixels) * pixelBytes) return {};
  const uint64_t bytes = uint64_t(pitch) * uint32_t(verticalPitch);
  if (bytes > std::numeric_limits<size_t>::max()) return {};
  return PlaneLayout{size_t(pitch), size_t(rows), size_t(bytes)};
}
inline constexpr bool planesFit(const PlaneLayout& y, const PlaneLayout& uv, uint64_t available) {
  return uint64_t(y.bytes) <= UINT64_MAX - uint64_t(uv.bytes) && uint64_t(y.bytes) + uint64_t(uv.bytes) <= available;
}
}
