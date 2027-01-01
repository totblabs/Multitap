#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

// amf-open-v1: how long an AMD card takes for a picture, from giving it to having its bytes (media.cpp Encoder::encode). No
// AMD card was there to measure it on, so each encoder that runs on one tells it twice: after its first two seconds of
// pictures at 60 a second, and after the minute that follows them. Its first picture is not in it: that one opens the engine.
namespace host {
inline constexpr uint32_t encodePaceRecordStage = 65;
// hostAction 200 stage 265, error: the mean in hundredths of a millisecond (bits 0-15) and the longest in tenths (16-31).
inline constexpr uint32_t encodePaceRecord(uint64_t meanUs, uint64_t longestUs) {
  return uint32_t(std::min<uint64_t>(meanUs / 10, 0xffff)) | uint32_t(std::min<uint64_t>(longestUs / 100, 0xffff)) << 16;
}
class EncodePace {
 public:
  // One coded picture of the encoder `generation` (Encoder counts them).
  std::optional<uint32_t> add(uint32_t generation, uint64_t us) {
    if (generation != generation_) { *this = {}; generation_ = generation; return {}; }
    if (told_ == 2) return {};
    ++count_; sum_ += us; longest_ = std::max(longest_, us);
    if (count_ < (told_ ? 3600u : 120u)) return {};
    const auto record = encodePaceRecord(sum_ / count_, longest_);
    ++told_; count_ = 0; sum_ = longest_ = 0; return record;
  }
 private:
  uint32_t generation_ = 0, count_ = 0, told_ = 0; uint64_t sum_ = 0, longest_ = 0;
};
}
