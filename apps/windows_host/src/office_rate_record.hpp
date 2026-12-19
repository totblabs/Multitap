#pragma once
// office-rate-v1 (hostAction 283): what the rules for a stream of bursts did (bitrate_controller.hpp, proofShare).
// At most one row a minute a stream, when one of them acted on a report:
//   `expected`  the target after it, in kbit/s
//   `stale`     the target before it, in kbit/s
//   `format`    the pace of bursts then, in kbit/s (0: the pacer's own, three times the target)
//   `items`     times a burst raised the target, since the last row
//   `cause`     times the pace of bursts was lowered to what arrived, since the last row
//   `error`     times the pacer's queue was full on a path with room (nothing cut), since the last row
// Nothing is written here: the session classes keep the gate (bitrate_session.hpp, track_bitrate.hpp), and whoever owns
// them writes the row (agent.hpp, recordOfficeRate).
#include <algorithm>
#include <cstdint>
#include <optional>

namespace host {
inline constexpr uint32_t officeRateAction = 283;
// Pure: the caller's clock.
class OfficeRateGate {
 public:
  struct Counts { uint64_t proofs = 0, pacings = 0, backlogs = 0; };
  struct Row { uint32_t kbps = 0, fromKbps = 0, paceKbps = 0, proofs = 0, pacings = 0, backlogs = 0; bool operator==(const Row&) const = default; };
  explicit OfficeRateGate(uint64_t windowUs = 60000000) : windowUs_(windowUs) {}
  // Around one report: the counts before and after it, the target before and after it, and the pace after it (bit/s).
  std::optional<Row> changed(uint64_t nowUs, const Counts& before, const Counts& after, int from, int to, int pace) {
    const bool acted = after.proofs != before.proofs || after.pacings != before.pacings || after.backlogs != told_.backlogs;
    if (!acted || (written_ && nowUs - atUs_ < windowUs_)) return std::nullopt;
    const auto kbps = [](int value) { return uint32_t(std::max(value, 0)) / 1000; };
    const auto since = [](uint64_t now, uint64_t then) { return uint32_t(std::min<uint64_t>(now - then, 1000000)); };
    const Row row{kbps(to), kbps(from), kbps(pace), since(after.proofs, told_.proofs), since(after.pacings, told_.pacings), since(after.backlogs, told_.backlogs)};
    written_ = true; atUs_ = nowUs; told_ = after;
    return row;
  }
 private:
  uint64_t windowUs_, atUs_ = 0; Counts told_; bool written_ = false;
};
// The controller's counts now (bitrate_controller.hpp).
template <class Controller> OfficeRateGate::Counts officeCounts(const Controller& controller) { return {controller.proofs(), controller.pacings(), controller.backlogs()}; }
}
