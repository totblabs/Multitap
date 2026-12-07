#pragma once
// A pause of the client's network, as the Host's UDP media path sees it (path-pause-v2).
//
// A wireless adapter that scans is off its channel for half a second to a second, and again a few seconds
// later (field 2026-12-07: a viewing PC, every 35 minutes; its own scan counter in the same 30 s each time).
// Nothing passes either way, then everything works again. The path's rule on silence (udp_media_path.hpp:
// video made whole nowhere for a second sends the stream to WebSocket for 30 s and more, or asks for a key
// frame again) was taken at fixed times after the pause began, whatever came of it:
//  - 0.9 s into it the last reports still said datagrams arrive, so a key frame was asked for into a path
//    that carried nothing (cause 3: rows on three Hosts at the scan's times);
//  - when the path came back, the reports the client had written while it was away came first. They say
//    nothing arrived, or echo a challenge two rotations old, and the stream left a path that had just proven
//    it works (cause 2: five of the six silent departures in the field, 2026-11-28 to 12-07);
//  - only a pause that had lasted a full second on both channels at that instant was held.
// Closed loop (udp_rate_loop_test.cpp, "away" rows): away for 0.9 s, three of ten phases left UDP and a still
// screen with sound was asked for eleven key frames; from 1.2 s on the old rule held.
//
// The rule here: the client reports on UDP every 100 ms by its timer, and on the broker channel
// (stream.feedback) every 100 ms while media arrives. Both unheard for quietUs is the client's network
// away, not this path: no verdict on silence is taken while that lasts. It ends when a UDP report is heard
// again, and the video then gets the second a switch gets for its key frame, once per silence. If the
// broker channel is heard again and UDP is not, UDP gets aloneUs to follow; after that the outage is UDP's
// alone and the verdict stands as before.
//
// What it cannot tell: UDP dead both ways under a broker channel that works, with media on UDP. Nothing
// arrives, so the client reports on neither. That was held before as well (a full second of both unheard).
#include <cstdint>

namespace host {
class UdpPathPause {
 public:
  static constexpr uint64_t quietUs = 300000, aloneUs = 500000;
  struct Step {
    bool hold = false;     // the client's network is away: no verdict on silence now
    bool again = false;    // a UDP report is heard again: the video's second starts now
    uint64_t endedUs = 0;  // a pause ended with a UDP report heard: how long it was unheard
  };
  // Every pump while media is on UDP. `udpHeardUs`: the last authenticated FEEDBACK; `wssHeardUs`: the last
  // stream.feedback on the broker channel, 0 when none ever came (then nothing is a pause). `silent`: the
  // path's own test (no newer video made whole for a second).
  Step step(uint64_t nowUs, uint64_t udpHeardUs, uint64_t wssHeardUs, bool silent) {
    Step out;
    if (!silent) graced_ = false;
    const bool udpQuiet = nowUs > udpHeardUs && nowUs - udpHeardUs >= quietUs;
    const bool wssQuiet = wssHeardUs && nowUs > wssHeardUs && nowUs - wssHeardUs >= quietUs;
    if (udpQuiet && wssQuiet) {
      if (!since_) since_ = udpHeardUs ? udpHeardUs : 1;
      alone_ = 0; out.hold = true; return out;
    }
    if (!since_) return out;
    if (!udpQuiet) {
      out.endedUs = nowUs - since_; since_ = alone_ = 0;
      if (!graced_) { graced_ = true; out.again = true; }
      return out;
    }
    // The broker channel is heard and UDP is not.
    if (!alone_) alone_ = nowUs;
    if (nowUs - alone_ < aloneUs) { out.hold = true; return out; }
    since_ = alone_ = 0; return out;
  }
  // Unheard for this long so far; 0 outside a pause.
  uint64_t lastingUs(uint64_t nowUs) const { return since_ && nowUs > since_ ? nowUs - since_ : 0; }
  void reset() { since_ = alone_ = 0; graced_ = false; }
 private:
  uint64_t since_ = 0, alone_ = 0; bool graced_ = false;
};
}
