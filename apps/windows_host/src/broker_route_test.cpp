#include "broker_route.hpp"
#include <iostream>
#include <stdexcept>
using namespace host;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
}
int main() {
  try {
    int passed = 0;
    for (const char* good : {"192.0.2.101", "0.0.0.0", "255.255.255.255", "198.51.100.1"})
      require(brokerRouteAddress(good).value_or(L"") == std::wstring(good, good + std::char_traits<char>::length(good)), "A valid address was refused");
    ++passed;
    for (const char* bad : {"", "vdi.example.com", "192.0.2", "192.0.2.101.1", "192.0.2.256", "192.0.2.101:443", "0192.0.2.101", "192..2.101", ".192.0.2", "192.0.2.", " 192.0.2.101", "1234.1.1.1", "::1"})
      require(!brokerRouteAddress(bad), "An address that is not a plain IPv4 literal passed");
    ++passed;
    BrokerRoute route;
    require(route.current(0).empty() && !route.offer(""), "A route existed before any offer");
    require(route.offer("192.0.2.101") && route.current(5) == L"192.0.2.101", "An offer was not taken");
    require(!route.offer("192.0.2.101"), "The same offer counted as a change");
    ++passed;
    route.failed(1000);
    require(route.current(1000).empty() && route.current(1000 + BrokerRoute::coolDownMs - 1).empty(), "A failed route was used inside the cool-down");
    require(route.current(1000 + BrokerRoute::coolDownMs) == L"192.0.2.101", "The route did not come back after the cool-down");
    ++passed;
    route.failed(2000);
    require(route.offer("192.0.2.102") && route.current(2001) == L"192.0.2.102", "A new address waited out the old one's cool-down");
    require(route.offer("not an address") && route.current(2002).empty(), "An invalid offer kept the old route");
    ++passed;
    // host-route-v2: the side channels' address is what the live Host channel went through.
    {
      BrokerRoute side;
      require(side.side(0).empty(), "A side channel had a route before any offer");
      require(side.offer("192.0.2.101") && side.side(1).empty(), "An offer alone sent the side channels to the route");
      side.channel(L"192.0.2.101");
      require(side.side(2) == L"192.0.2.101", "A channel connected through the route did not lend it to the side channels");
      side.channel(L"");
      require(side.side(3).empty(), "The side channels kept the route after the Host channel ended");
      side.channel(L"");
      require(side.side(4).empty(), "A channel connected by DNS lent a route");
      ++passed;
      // A side dial that failed there: DNS for the cool-down, and the Host channel's own route stays.
      side.channel(L"192.0.2.101"); side.sideFailed(1000);
      require(side.side(1000).empty() && side.side(1000 + BrokerRoute::coolDownMs - 1).empty(), "A failed side route was used inside the cool-down");
      require(side.current(1000) == L"192.0.2.101", "A side failure took the Host channel's route away");
      require(side.side(1000 + BrokerRoute::coolDownMs) == L"192.0.2.101", "The side route did not come back after the cool-down");
      side.sideFailed(2000); side.failed(2000);
      require(side.current(2001).empty() && side.side(2001).empty(), "Both failures did not hold");
      ++passed;
      // A fresh proof (the channel connected through the route again) ends the side cool-down.
      side.sideFailed(3000); side.channel(L""); side.channel(L"192.0.2.101");
      require(side.side(3001) == L"192.0.2.101", "A new proof did not end the side cool-down");
      // The same proof repeated keeps a failure.
      side.sideFailed(4000); side.channel(L"192.0.2.101");
      require(side.side(4001).empty(), "The same connection counted as a new proof");
      ++passed;
      // The Broker's offer changed or went away: what the channel went through is no longer offered.
      side.channel(L""); side.channel(L"192.0.2.101");
      require(side.offer("192.0.2.102") && side.side(5000).empty(), "The side channels kept an address the Broker no longer offers");
      side.channel(L"192.0.2.102");
      require(side.side(5001) == L"192.0.2.102", "The new address was not lent after the channel connected through it");
      require(side.offer("") && side.side(5002).empty(), "A cleared offer left the side channels on the route");
      ++passed;
      // One record for each side since the proof, again after the next proof.
      BrokerRoute notes; notes.offer("192.0.2.101"); notes.channel(L"192.0.2.101");
      require(notes.sideNote(RouteSide::drive) && !notes.sideNote(RouteSide::drive), "A side was noted twice for one proof");
      require(notes.sideNote(RouteSide::clipboard) && notes.sideNote(RouteSide::usb) && notes.sideNote(RouteSide::print) && !notes.sideNote(RouteSide::usb), "The four sides do not have a note each");
      notes.channel(L""); notes.channel(L"192.0.2.101");
      require(notes.sideNote(RouteSide::drive), "A new proof did not allow a new note");
      ++passed;
    }
    std::cout << "Broker route checks passed: " << passed << '\n';
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
