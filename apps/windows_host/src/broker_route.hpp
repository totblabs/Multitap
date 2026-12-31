#pragma once
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
// host-route-v1 (Broker MULTITAP_HOST_ROUTE, sent in host.capabilities.ack): the Broker's
// address inside this network. A router that loops traffic for its own public address
// back (hairpin NAT) stalled the Host channel 80-90 ms every 2.1 s in the field;
// this skips it. WinHTTP still sends and checks the public name (SNI,
// certificate), so only the address lookup changes. After a routed attempt fails, the
// next ones use DNS for ten minutes.
//
// host-route-v2: a session's side channels (clipboard, folders, USB, printing) take the
// address the Host channel is connected through at that moment (broker_route_dial.hpp).
// The live channel is the proof that this Host reaches the route, so a Host outside the
// network never tries it for them. A side dial that got no answer there sends the next
// side dials by DNS for the same ten minutes; the Host channel's own route is not
// touched by that. Until 1.1.96 the four went round the router while the channel and
// the UDP media went straight.
namespace host {
// stage 1 the Host channel connected through the route, 2 it failed there;
// 3 a side channel's first dial through it since then (cause: RouteSide), 4 a side dial failed there.
inline constexpr uint32_t brokerRouteAction = 272;
enum class RouteSide : unsigned { clipboard = 1, drive = 2, usb = 3, print = 4, console = 5 };
// A dotted IPv4 literal, or nothing.
inline std::optional<std::wstring> brokerRouteAddress(const std::string& value) {
  if (value.empty() || value.size() > 15) return std::nullopt;
  int parts = 0, digits = 0, octet = 0;
  for (const char ch : value) {
    if (ch == '.') { if (!digits || ++parts > 3) return std::nullopt; digits = octet = 0; continue; }
    if (ch < '0' || ch > '9' || (digits == 1 && octet == 0)) return std::nullopt;
    octet = octet * 10 + (ch - '0'); if (++digits > 3 || octet > 255) return std::nullopt;
  }
  if (parts != 3 || !digits) return std::nullopt;
  return std::wstring(value.begin(), value.end());
}
class BrokerRoute {
 public:
  static constexpr uint64_t coolDownMs = 600000;
  // The Broker's offer; anything but an IPv4 literal clears the route. True when it changed.
  bool offer(const std::string& value) {
    const auto next = brokerRouteAddress(value).value_or(std::wstring());
    std::lock_guard lock(mutex_);
    if (next == route_) return false;
    route_ = next; failed_ = false;
    return true;
  }
  // The Host channel got its WebSocket through `address` (empty: by DNS), or it ended (empty).
  void channel(const std::wstring& address) {
    std::lock_guard lock(mutex_);
    if (address == channel_) return;
    channel_ = address; sideFailed_ = false; sideNoted_ = 0;
  }
  // Where a side channel dials now: what the live Host channel went through while it is
  // still the Broker's offer, or nothing (DNS).
  std::wstring side(uint64_t nowMs) const {
    std::lock_guard lock(mutex_);
    return channel_ != route_ || (sideFailed_ && nowMs - sideFailedAt_ < coolDownMs) ? std::wstring() : channel_;
  }
  void sideFailed(uint64_t nowMs) { std::lock_guard lock(mutex_); sideFailed_ = true; sideFailedAt_ = nowMs; }
  // True once for each side since the Host channel last proved the route: one record, not one a dial.
  bool sideNote(RouteSide side) {
    std::lock_guard lock(mutex_);
    const unsigned bit = 1u << (unsigned(side) & 31);
    if (sideNoted_ & bit) return false;
    sideNoted_ |= bit; return true;
  }
  std::wstring current(uint64_t nowMs) const {
    std::lock_guard lock(mutex_);
    return failed_ && nowMs - failedAt_ < coolDownMs ? std::wstring() : route_;
  }
  void failed(uint64_t nowMs) { std::lock_guard lock(mutex_); failed_ = true; failedAt_ = nowMs; }
 private:
  mutable std::mutex mutex_;
  std::wstring route_, channel_;
  bool failed_ = false, sideFailed_ = false;
  uint64_t failedAt_ = 0, sideFailedAt_ = 0;
  unsigned sideNoted_ = 0;
};
inline BrokerRoute& brokerRoute() { static BrokerRoute route; return route; }
}
