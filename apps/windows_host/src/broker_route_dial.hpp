#pragma once
#include "broker_route.hpp"
#include "operational_log.hpp"
#include <windows.h>
#include <winhttp.h>
#include <atomic>
// host-route-v2 (broker_route.hpp): one dial of a session's side channel. Made right
// before the request is sent, so the only failures it can see are the network's;
// answered() once the server's response came (any status: the route carried it).
// The request keeps the public name (SNI, certificate, Host header); only the
// address it resolves changes, as for the Host channel.
namespace host {
class RoutedSideDial {
 public:
  // stopped: the channel's own stop flag. A dial its owner ended says nothing about the route.
  RoutedSideDial(HINTERNET request, RouteSide side, const std::atomic<bool>* stopped = nullptr, BrokerRoute& route = brokerRoute())
      : route_(route), side_(side), stopped_(stopped) {
    const auto address = route_.side(GetTickCount64());
    routed_ = !address.empty() && WinHttpSetOption(request, WINHTTP_OPTION_RESOLUTION_HOSTNAME, const_cast<wchar_t*>(address.c_str()), DWORD(address.size() * sizeof(wchar_t))) != FALSE;
  }
  RoutedSideDial(const RoutedSideDial&) = delete;
  RoutedSideDial& operator=(const RoutedSideDial&) = delete;
  ~RoutedSideDial() {
    if (!routed_ || answered_ || (stopped_ && stopped_->load())) return;
    route_.sideFailed(GetTickCount64());
    recordHostEvent("hostAction", {{"action", brokerRouteAction}, {"stage", 4}, {"ok", 0}, {"cause", int64_t(side_)}});
  }
  void answered() {
    if (!routed_ || answered_) return;
    answered_ = true;
    if (route_.sideNote(side_)) recordHostEvent("hostAction", {{"action", brokerRouteAction}, {"stage", 3}, {"ok", 1}, {"cause", int64_t(side_)}});
  }
  bool routed() const { return routed_; }
 private:
  BrokerRoute& route_;
  RouteSide side_;
  const std::atomic<bool>* stopped_;
  bool routed_ = false, answered_ = false;
};
}
