#pragma once
// return-late-v1: a path that works toward the client while everything toward the Host arrives late.
//
// Field 2026-12-19, one desktop for twenty minutes (its own network card or what is behind it): the client's
// reports and the broker channel reached the Host 0.7 to 3 s late, again and again, while every picture the Host
// sent on UDP arrived on time. A second without a report reads as a dead UDP path (udp_path_pause.hpp waits for
// both channels, and half a second more when one of them is heard alone), so the stream left for WebSocket six
// times, for 30 s to 4 minutes. There TCP waits for its acknowledgements, which were as late as the reports: all
// 30 stalls of 1 to 2.8 s fell in those stretches, none on UDP.
//
// What tells it apart is seen when the reports come back. The client writes one every 100 ms whatever happens, with
// its count of what arrived: after a silence that was the reports' own, the count says that what left meanwhile
// arrived, and it grew from one report to the next. A network that held everything both ways gives the same last
// count, but its reports stand still until the one after it let go: that is a pause (udp_path_pause.hpp), not this.
//
// After one such silence, for rememberUs:
//   - the next ones get patienceUs alone instead of half a second. A path that dies for good in that time is left
//     about four seconds later than before, and that takes the memory away;
//   - a stream that left for that very silence (nothing was known yet) comes back at once, not after its backoff.
//     Once in rememberUs: a path that fails again after that waits like any other.
#include <algorithm>
#include <cstdint>

namespace host {
class UdpReturnLate {
 public:
  static constexpr uint64_t leastUs = 500000, judgeUs = 400000, rememberUs = 600000000, patienceUs = 4000000, returnUs = 10000000;
  static constexpr uint32_t reportsLeast = 3, sentLeast = 3;
  // Every authenticated FEEDBACK on either path, also one whose echo is stale (a network that held both ways gives
  // just those): the datagrams that have left here so far, and the client's count of those that arrived. True when
  // the silence before it turns out to have been the reports' own.
  bool report(uint64_t nowUs, uint64_t sent, uint32_t received) {
    if (!at_) { at_ = nowUs; sent_ = sent; received_ = last_ = received; return false; }
    if (int32_t(received - last_) < 0) return false;  // overtaken on the way: old news
    if (nowUs - at_ >= leastUs) { judgeUntil_ = nowUs + judgeUs; reports_ = moved_ = 0; last_ = received_; }
    at_ = nowUs;
    if (judgeUntil_) {
      ++reports_; if (received != last_) ++moved_; last_ = received;
      const uint64_t left = sent - sent_, arrived = uint32_t(received - received_);
      // Two in five: a still screen without sound sends one datagram in 200 ms, so every second report grows.
      const bool whole = left >= sentLeast && arrived <= left && left - arrived <= std::max<uint64_t>(2, left / 10);
      if (whole && reports_ >= reportsLeast && moved_ * 5 >= reports_ * 2) { judgeUntil_ = 0; provenAt_ = nowUs; sent_ = sent; received_ = received; return true; }
      if (nowUs < judgeUntil_) return false;
      judgeUntil_ = 0;
    }
    sent_ = sent; received_ = received; return false;
  }
  // How long UDP gets when it alone is unheard (udp_path_pause.hpp), `otherwise` with nothing known.
  uint64_t patience(uint64_t nowUs, uint64_t otherwise) const { return provenAt_ && nowUs - provenAt_ < rememberUs ? patienceUs : otherwise; }
  // Media left UDP because no report came.
  void left(uint64_t nowUs) { leftAt_ = nowUs; provenAt_ = 0; }
  // `report` said true with media on WebSocket: whether it left for that silence, and may come back now.
  bool mayReturn(uint64_t nowUs) {
    if (!leftAt_ || nowUs - leftAt_ >= returnUs || (returnedAt_ && nowUs - returnedAt_ < rememberUs)) return false;
    leftAt_ = 0; returnedAt_ = nowUs; return true;
  }
 private:
  uint64_t at_ = 0, sent_ = 0, judgeUntil_ = 0, provenAt_ = 0, leftAt_ = 0, returnedAt_ = 0;
  uint32_t received_ = 0, last_ = 0, reports_ = 0, moved_ = 0;
};
}
