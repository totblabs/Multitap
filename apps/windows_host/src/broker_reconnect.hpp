#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
// Restart recovery. The wait before the Host dials its broker
// channel again. It used to be a fixed 2 s after any end. A broker update
// restarts the broker process (field: 13 forced stream ends in a
// day), and every stream of that broker then waited for its Host's next dial
// before it could start again. The broker now closes the channel with 1012
// Service Restart (server/src/relay.mjs); a released broker only sends a Host
// with a stream session.stop "server_stopping" before it drops the channel.
// After such an end the waits are 250 ms, 500 ms, then 1 s, each 80-120 %
// (jitter: Hosts of one broker do not all arrive at once), for at most
// restartMs.size() dials; then the released 2 s. Within rearmMs at most
// sequences of them start, so a broker that keeps accepting and closing with
// 1012 is not dialled faster than once per 15 s on average; a channel lost again
// a few seconds after it came back (a proxy that reloads twice, a path that
// flaps) does not leave its picture dark for the 2 s.
//
// A lost channel takes the same steps. Field 11-30 to 12-06: the channels of
// all Hosts dropped within the same seconds 15 times (no close frame, mostly
// 12030). Where the broker recorded the end it saw it within 0.3 s (once 5.4 s
// late), and in 11 of the 15 the Hosts' first dial after the 2 s wait got
// through. Since Host 1.1.55 keeps a stream through such a loss, its picture
// stayed dark those 2 s for nothing. Every other end (a close frame, a refused
// capabilities ACK, a control message that failed) keeps the released fixed 2 s.
//
// A Host that keeps a stream for the next channel (host_resume.hpp) takes steps
// of its own: heldMs, for as long as the app waits as well. The picture stands
// still until both are back. A broker update is without a broker for little more
// than a second since 1.2.105, and steps of 1 s would add up to another one
// (field, updates of 12-24 and 12-25: the apps 0.4 to 0.7 s after the new broker
// listened, the Hosts up to 2.6 s, after they had gone on to the 2 s).
#include <string_view>
namespace host {
class BrokerReconnectWait {
 public:
  static constexpr uint32_t normalMs = 2000;
  static constexpr std::array<uint32_t, 6> restartMs{250, 500, 1000, 1000, 1000, 1000};
  static constexpr uint32_t heldMs = 250, heldLateMs = 500;
  static constexpr size_t heldDials = 32, heldLateDials = 14;
  static constexpr uint64_t rearmMs = 45000;
  static constexpr size_t sequences = 3;
  // How long a dial may wait for the answer to its connection request. WinHTTP counts this in steps of 4 s (measured
  // 12-19: 8000 gives up after 12.0 s, anything up to 3000 after 4.0 s). A request that got lost while the broker's proxy
  // started cost those 12 s: field 12-14, 12.4 s on two Hosts at once, with the picture up and nobody's mouse or keyboard
  // arriving. In a fast sequence the next dial sends a fresh request after 4 s instead. It does not bound a proxy that
  // accepts and then stays silent; that wait is the receive timeout, which is left alone.
  static constexpr uint32_t normalConnectMs = 8000, fastConnectMs = 2000;
  // The channel, or a dial, ended. fast: the broker said it restarts, or the
  // channel was lost (hostChannelLost). random: any value (the jitter). held: a
  // stream waits for the next channel. The wait in milliseconds.
  uint32_t next(bool fast, uint64_t nowMs, uint32_t random, bool held = false) {
    if (fast && !fast_ && (armed_ < sequences || nowMs - armedAt_[armed_ % sequences] >= rearmMs)) { armedAt_[armed_++ % sequences] = nowMs; fast_ = true; step_ = 0; }
    if (!fast_ || step_ >= (held ? heldDials + heldLateDials : restartMs.size())) { fast_ = false; return normalMs; }
    const uint32_t base = !held ? restartMs[step_] : step_ < heldDials ? heldMs : heldLateMs;
    ++step_;
    return base * 4 / 5 + uint32_t(uint64_t(random % 1001) * (base * 2 / 5) / 1000);
  }
  // The channel is up again: a restart sequence is over.
  void connected() { fast_ = false; }
  bool restarting() const { return fast_; }
  uint32_t connectMs() const { return fast_ ? fastConnectMs : normalConnectMs; }
 private:
  std::array<uint64_t, sequences> armedAt_{}; size_t armed_ = 0, step_ = 0; bool fast_ = false;
};
// The end of a channel was a broker restart: its close frame said 1012, or the
// broker's session.stop said server_stopping at most 5 s before.
inline bool brokerRestartClose(uint32_t remoteCloseCode, uint64_t stoppingAtMs, uint64_t nowMs) {
  return remoteCloseCode == 1012 || (stoppingAtMs != 0 && nowMs >= stoppingAtMs && nowMs - stoppingAtMs <= 5000);
}
// The channel that ended was up and its transport failed: no close frame, and
// the first close of the channel was a failed receive (transport_closed with a
// receive error), a failed write, a silent broker or a stalled send. firstClose
// is the reason the first close of the channel gave ("" when none did).
inline bool hostChannelLost(std::string_view firstClose, uint32_t receiveError, uint32_t remoteCloseCode) {
  if (remoteCloseCode != 0) return false;
  if (firstClose == "transport_closed") return receiveError != 0;
  return firstClose == "send_failed" || firstClose == "heartbeat_timeout" || firstClose == "send_queue_stalled";
}
}
