#pragma once
// path-edge-v1 (hostAction 278): the rate stepped back from the edge of the path (bitrate_controller.hpp, edgeBack).
//
// A stream on a link that carries less than it would use raises its rate into the link, sees the link's queue begin
// to stand, and steps back. That is the rule at work, not a fault. The row says that this stream's rate is the
// path's and not its own choice, how often it came to the edge, and at what rate:
//   `expected`  the target the step left, in kbit/s
//   `stale`     the queue that stood then, in ms above the path's own round trip
//   `items`     steps that got no row since the last one (a stream writes one row a minute at most; `expected` and
//               `stale` are then those of the deepest queue among them and this one)
// path-floor-v1 (hostAction 287): a delay that stood was not a queue of ours and became the path's own (floorSpanUs):
//   `expected`  the target after that report, in kbit/s
//   `stale`     how much longer the path had become, in ms
//   `items`     the same as above
//   `format`    path-noise-v1: how far the round trip varied by itself then, in ms (0: under 10)
// Nothing is written here: the session classes keep the gate (bitrate_session.hpp, track_bitrate.hpp), and whoever
// owns them writes the row (agent.hpp, recordPathEdge).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace host {
inline constexpr uint32_t pathEdgeAction = 278, pathFloorAction = 287;
// Pure: the caller's clock. One row at most every window; what gets none is counted into the next.
class PathEdgeGate {
 public:
  explicit PathEdgeGate(uint64_t windowUs = 60000000) : windowUs_(windowUs) {}
  struct Row { uint32_t kbps = 0, queueMs = 0, more = 0, noiseMs = 0; bool operator==(const Row&) const = default; };
  // One step back: the target it left (bit/s) and the queue that stood then (ms).
  std::optional<Row> stepped(uint64_t nowUs, int fromBitrate, double queueMs, double noiseMs = 0) {
    const uint32_t queue = uint32_t(std::lround(std::clamp(queueMs, 0.0, 60000.0)));
    if (!pending_ || queue >= deepest_.queueMs) deepest_ = {uint32_t(std::max(fromBitrate, 0)) / 1000, queue, 0, uint32_t(std::lround(std::clamp(noiseMs, 0.0, 60000.0)))};
    pending_ = true;
    if (written_ && nowUs - atUs_ < windowUs_) { ++skipped_; return std::nullopt; }
    Row row = deepest_; row.more = skipped_;
    written_ = true; atUs_ = nowUs; skipped_ = 0; pending_ = false;
    return row;
  }
 private:
  uint64_t windowUs_, atUs_ = 0; Row deepest_; uint32_t skipped_ = 0; bool written_ = false, pending_ = false;
};
}
