// host-route-v2: RoutedSideDial with real WinHTTP requests. The request names a host that
// does not exist; only the route can take it to the listener on this PC.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "broker_route_dial.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
using namespace host;
namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Handle {
  HINTERNET value;
  explicit Handle(HINTERNET handle) : value(handle) { require(value != nullptr, "WinHTTP handle"); }
  ~Handle() { WinHttpCloseHandle(value); }
};
// Answers one request with 200 and keeps what it was asked.
struct Listener {
  SOCKET socket = INVALID_SOCKET; unsigned short port = 0; std::string asked; std::thread thread;
  Listener() {
    socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); require(socket != INVALID_SOCKET, "Listener");
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 && listen(socket, 1) == 0, "Listen");
    int length = sizeof(address); getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length); port = ntohs(address.sin_port);
  }
  void serve() {
    thread = std::thread([this] {
      const SOCKET peer = accept(socket, nullptr, nullptr); if (peer == INVALID_SOCKET) return;
      char buffer[2048]; while (asked.find("\r\n\r\n") == std::string::npos) { const int got = recv(peer, buffer, sizeof(buffer), 0); if (got <= 0) break; asked.append(buffer, size_t(got)); }
      const char answer[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
      send(peer, answer, int(sizeof(answer) - 1), 0); shutdown(peer, SD_SEND); closesocket(peer);
    });
  }
  ~Listener() { closesocket(socket); if (thread.joinable()) thread.join(); }
};
// One GET to http://<name>:<port>/side as a side channel would dial it. True when a response came.
bool dial(BrokerRoute& route, const wchar_t* name, unsigned short port, const std::atomic<bool>* stopped, bool& routed) {
  Handle session(WinHttpOpen(L"MultitapHostBrokerRouteDialTest", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  WinHttpSetTimeouts(session.value, 3000, 3000, 3000, 3000);
  Handle connection(WinHttpConnect(session.value, name, port, 0));
  Handle request(WinHttpOpenRequest(connection.value, L"GET", L"/side", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0));
  RoutedSideDial side(request.value, RouteSide::drive, stopped, route); routed = side.routed();
  if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.value, nullptr)) return false;
  side.answered(); return true;
}
}
int main() {
  try {
    WSADATA data{}; require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock");
    int passed = 0; const wchar_t* name = L"side-channel.multitap.invalid"; bool routed = false;
    const auto now = [] { return GetTickCount64(); };
    // The route carries a request for a name that resolves nowhere, and the server still sees that name.
    {
      Listener listener; listener.serve();
      BrokerRoute route; route.offer("127.0.0.1"); route.channel(L"127.0.0.1");
      require(dial(route, name, listener.port, nullptr, routed) && routed, "A routed side dial did not reach the route's address");
      listener.thread.join();
      require(listener.asked.rfind("GET /side HTTP/1.1\r\n", 0) == 0, "The listener got another request");
      require(listener.asked.find("Host: side-channel.multitap.invalid:" + std::to_string(listener.port) + "\r\n") != std::string::npos, "The request lost the public name");
      require(route.side(now()) == L"127.0.0.1" && !route.sideNote(RouteSide::drive) && route.sideNote(RouteSide::usb), "An answered dial was not noted once, or it ended the route");
      ++passed;
    }
    // No live Host channel through the route: the dial is left alone (here it has nowhere to go).
    {
      Listener listener; listener.serve();
      BrokerRoute route; route.offer("127.0.0.1");
      const bool answered = dial(route, name, listener.port, nullptr, routed);
      require(!routed && !answered, "A dial without the channel's proof was sent to the route");
      route.channel(L"127.0.0.1");
      require(route.side(now()) == L"127.0.0.1", "An unrouted failure counted against the route");
      require(dial(route, name, listener.port, nullptr, routed) && routed, "The listener was not reached once the channel proved the route");
      ++passed;
    }
    // Nothing answers at the route: the next side dials go by DNS, the Host channel's route stays.
    {
      unsigned short closed = 0; { Listener gone; closed = gone.port; }
      BrokerRoute route; route.offer("127.0.0.1"); route.channel(L"127.0.0.1");
      require(!dial(route, name, closed, nullptr, routed) && routed, "A dial to a closed port was answered");
      const auto at = now();
      require(route.side(at).empty() && route.current(at) == L"127.0.0.1", "A failed routed side dial did not send the next ones by DNS, or it took the channel's route");
      Listener listener; listener.serve();
      require(!dial(route, name, listener.port, nullptr, routed) && !routed, "A side dial inside the cool-down went to the route");
      ++passed;
      // A dial its own channel stopped says nothing about the route.
      BrokerRoute other; other.offer("127.0.0.1"); other.channel(L"127.0.0.1");
      std::atomic<bool> stopped{true};
      require(!dial(other, name, closed, &stopped, routed) && routed && other.side(now()) == L"127.0.0.1", "A stopped channel's dial counted against the route");
      stopped = false;
      require(!dial(other, name, closed, &stopped, routed) && other.side(now()).empty(), "A running channel's failed dial did not count");
      ++passed;
    }
    WSACleanup();
    std::cout << "Broker route dial checks passed: " << passed << '\n';
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
