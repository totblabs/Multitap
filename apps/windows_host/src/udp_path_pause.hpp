#pragma once
// A pause of the client's network, as the Host's UDP media path sees it (path-pause-v3).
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
// UDP dead both ways under a broker channel that works looks the same on those two: nothing arrives, so the
// client reports on neither, and the stream stayed on the dead path until the client gave up (its watchdog:
// 15 s without a picture). Before any pause rule it had gone to WebSocket within a second. What tells the two
// apart is the client's ping on the broker channel, sent every second whatever arrives: a network that is
// away sends none, one that works keeps sending them. A ping heard pingAfterUs or more after the last UDP
// report says the client is there and UDP is not, and UDP gets aloneUs from then on as above. The margin is
// a full second because a ping written just before a pause can still arrive through a slow broker channel
// after UDP fell quiet; one heard when a pause ends comes with UDP reports 100 ms behind it at most.
#include <cstdint>

namespace host {
class UdpPathPause {
 public:
  static constexpr uint64_t quietUs = 300000, aloneUs = 500000, pingAfterUs = 1000000;
  struct Step {
    bool hold = false;     // the client's network is away: no verdict on silence now
    bool again = false;    // a UDP report is heard again: the video's second starts now
    bool patient = false;  // held only because the way back is known to be late
    uint64_t endedUs = 0;  // a pause ended with a UDP report heard: how long it was unheard
  };
  // Every pump while media is on UDP. `udpHeardUs`: the last authenticated FEEDBACK; `wssHeardUs`: the last
  // stream.feedback on the broker channel, 0 when none ever came (then nothing is a pause); `pingHeardUs`:
  // the client's last ping there, 0 when none came. `silent`: the path's own test (no newer video made whole
  // for a second).
  // `patience`: how long UDP gets alone. More than aloneUs when the way back is known to be late
  // (udp_return_late.hpp); a silence on UDP alone, the broker channel heard all along, is then a pause as well.
  Step step(uint64_t nowUs, uint64_t udpHeardUs, uint64_t wssHeardUs, uint64_t pingHeardUs, bool silent, uint64_t patience = aloneUs) {
    Step out;
    if (!silent) graced_ = false;
    if (nowUs <= udpHeardUs || nowUs - udpHeardUs < quietUs) {  // heard on UDP: no pause, or the end of one
      if (since_) { out.endedUs = nowUs - since_; if (!graced_) { graced_ = true; out.again = true; } }
      since_ = alone_ = 0; return out;
    }
    const bool wssQuiet = wssHeardUs && nowUs > wssHeardUs && nowUs - wssHeardUs >= quietUs;
    // The client's network works: it pinged well after its last report on UDP. This stays so until a UDP
    // report is heard, as both times stand until then.
    const bool pinged = pingHeardUs && pingHeardUs >= udpHeardUs + pingAfterUs;
    if (wssQuiet) {
      if (!since_) since_ = udpHeardUs ? udpHeardUs : 1;
      if (!pinged) { alone_ = 0; out.hold = true; return out; }
    } else if (!since_) {
      if (patience <= aloneUs) return out;
      since_ = udpHeardUs ? udpHeardUs : 1;
    }
    // The client is heard on the broker channel and not on UDP. alone_ stands until UDP is heard again, so
    // the verdict is not held a second time.
    if (!alone_) alone_ = nowUs;
    if (nowUs - alone_ < patience) { out.hold = true; out.patient = nowUs - alone_ >= aloneUs; return out; }
    since_ = 0; return out;
  }
  // Unheard for this long so far; 0 outside a pause.
  uint64_t lastingUs(uint64_t nowUs) const { return since_ && nowUs > since_ ? nowUs - since_ : 0; }
  void reset() { since_ = alone_ = 0; graced_ = false; }
 private:
  uint64_t since_ = 0, alone_ = 0; bool graced_ = false;
};
}
