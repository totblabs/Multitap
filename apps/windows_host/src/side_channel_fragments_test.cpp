// Drive and print redirection through their actual WinHTTP channels (drive_channel.hpp, print_redirection.hpp)
// against a fake broker on 127.0.0.1 over plain HTTP (the Host's consented http origin). The broker pings each
// socket every millisecond, as the relay pings them, and reads every frame as the relay's ws library validates it.
// WinHTTP answers a ping from the receiving thread while the sending thread writes (websocket_send.hpp), so a
// large message must leave as frames of at most webSocketFragmentBytes, and every message must arrive whole and in
// order. Loopback only: no real broker, TLS, drive, printer or device.
#include <winsock2.h>  // before windows.h
#include "drive_channel.hpp"
#include "print_redirection.hpp"
#include "websocket_send.hpp"
#include <bcrypt.h>
#include <wincrypt.h>
#include <algorithm>
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
namespace {
unsigned checks = 0;
void require(bool ok, const std::string& reason) { ++checks; if (!ok) throw std::runtime_error(reason); }
constexpr const char* testSession = "12345678-1234-4234-8234-123456789abc";
std::string acceptKey(const std::string& key) {
  const std::string input = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  BCRYPT_ALG_HANDLE algorithm = nullptr; UCHAR digest[20]{};
  require(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA1_ALGORITHM, nullptr, 0) == 0, "SHA-1 provider");
  const auto status = BCryptHash(algorithm, nullptr, 0, PUCHAR(input.data()), ULONG(input.size()), digest, sizeof(digest));
  BCryptCloseAlgorithmProvider(algorithm, 0); require(status == 0, "SHA-1 hash");
  char text[64]{}; DWORD length = sizeof(text);
  require(CryptBinaryToStringA(digest, sizeof(digest), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, text, &length), "Base64");
  return std::string(text, length);
}
bool readable(SOCKET socket, DWORD ms) { fd_set set; FD_ZERO(&set); FD_SET(socket, &set); timeval wait{LONG(ms / 1000), LONG(ms % 1000) * 1000}; return select(0, &set, nullptr, nullptr, &wait) == 1; }
bool readExact(SOCKET socket, uint8_t* data, size_t size) {
  while (size) { const int got = recv(socket, reinterpret_cast<char*>(data), int(std::min<size_t>(size, 1 << 20)), 0); if (got <= 0) return false; data += got; size -= size_t(got); }
  return true;
}
void write(SOCKET socket, const std::string& bytes) { require(send(socket, bytes.data(), int(bytes.size()), 0) == int(bytes.size()), "Fake broker write"); }
std::string header(const std::string& request, const std::string& name) {
  std::string lower = request, key = name;
  for (auto& c : lower) c = char(tolower(static_cast<unsigned char>(c)));
  for (auto& c : key) c = char(tolower(static_cast<unsigned char>(c)));
  const auto at = lower.find("\r\n" + key + ":"); if (at == std::string::npos) return {};
  auto start = at + key.size() + 3; while (request[start] == ' ') ++start;
  return request.substr(start, request.find("\r\n", start) - start);
}
// One upgraded socket: what arrived, and the first frame the relay would have refused.
struct Received {
  std::mutex mutex; std::vector<std::string> messages; std::string failure;
  std::atomic<size_t> count{0}, pings{0}, pongs{0}, frames{0}, largest{0}; std::atomic<bool> ended{false};
  std::string fail() { std::lock_guard lock(mutex); return failure; }
};
void serve(SOCKET peer, Received& out) {
  std::atomic<bool> done{false};
  std::thread pinger([&] {
    static constexpr unsigned char ping[2] = {0x89, 0};
    while (!done) { if (send(peer, reinterpret_cast<const char*>(ping), 2, 0) != 2) break; ++out.pings; Sleep(1); }
  });
  std::vector<uint8_t> payload; std::string message; bool inMessage = false;
  const auto failed = [&](const std::string& reason) { std::lock_guard lock(out.mutex); if (out.failure.empty()) out.failure = reason; };
  for (;;) {
    uint8_t head[2]; if (!readExact(peer, head, 2)) break;
    const bool fin = head[0] & 0x80; const int rsv = (head[0] >> 4) & 7, opcode = head[0] & 15; const bool masked = head[1] & 0x80; uint64_t length = head[1] & 127;
    if (length == 126) { uint8_t ext[2]; if (!readExact(peer, ext, 2)) break; length = (uint64_t(ext[0]) << 8) | ext[1]; }
    else if (length == 127) { uint8_t ext[8]; if (!readExact(peer, ext, 8)) break; length = 0; for (const auto value : ext) length = (length << 8) | value; }
    const bool control = opcode >= 8;
    if (rsv || !masked || (opcode > 2 && opcode < 8) || opcode > 10 || (control && (!fin || length > 125)) || (opcode == 0 && !inMessage) ||
        ((opcode == 1 || opcode == 2) && inMessage) || length > 8 * 1024 * 1024) { failed("a frame the relay refuses (pong inside a frame?)"); break; }
    uint8_t mask[4]; if (!readExact(peer, mask, 4)) break;
    payload.resize(size_t(length)); if (length && !readExact(peer, payload.data(), payload.size())) break;
    for (size_t n = 0; n < payload.size(); ++n) payload[n] ^= mask[n & 3];
    ++out.frames;
    if (opcode == 10) { ++out.pongs; continue; }
    if (opcode == 9) continue;
    if (opcode == 8) break;
    if (length > out.largest) out.largest = size_t(length);
    message.append(reinterpret_cast<const char*>(payload.data()), payload.size()); inMessage = !fin;
    if (fin) { { std::lock_guard lock(out.mutex); out.messages.push_back(std::move(message)); } message.clear(); ++out.count; }
  }
  done = true; pinger.join(); shutdown(peer, SD_BOTH); closesocket(peer); out.ended = true;
}
struct FakeBroker {
  SOCKET listener = INVALID_SOCKET; uint16_t port = 0; std::atomic<bool> stopping{false};
  Received drive, print; std::vector<std::thread> sockets; std::thread thread;
  FakeBroker() {
    WSADATA data{}; require(!WSAStartup(MAKEWORD(2, 2), &data), "Winsock");
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    require(listener != INVALID_SOCKET && !bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) && !listen(listener, 8) &&
            !getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length), "Fake broker listen");
    port = ntohs(address.sin_port);
    thread = std::thread([this] { run(); });
  }
  ~FakeBroker() { stopping = true; if (thread.joinable()) thread.join(); for (auto& socket : sockets) if (socket.joinable()) socket.join(); closesocket(listener); WSACleanup(); }
  std::string origin() const { return "http://127.0.0.1:" + std::to_string(port); }
  void run() {
    while (!stopping) {
      if (!readable(listener, 50)) continue;
      const SOCKET peer = accept(listener, nullptr, nullptr); if (peer == INVALID_SOCKET) continue;
      std::string request; char chunk[1024];
      while (request.find("\r\n\r\n") == std::string::npos && readable(peer, 5000)) { const int got = recv(peer, chunk, sizeof(chunk), 0); if (got <= 0) break; request.append(chunk, size_t(got)); }
      const auto path = std::string("GET /api/v1/hosts/sessions/") + testSession;
      if (request.rfind("GET /healthz ", 0) == 0) {
        const auto body = "{\"service\":\"multitap-broker\",\"status\":\"ok\",\"authentication\":\"id-password\",\"media\":\"relay-v1\",\"transport\":{\"protocol\":\"broker-transport-v1\",\"publicOrigin\":\"" + origin() + "\",\"scheme\":\"http\",\"allowInsecureHttp\":true,\"directTls\":false}}";
        write(peer, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        shutdown(peer, SD_SEND); closesocket(peer);
      } else if (request.rfind(path + "/drive ", 0) == 0 || request.rfind(path + "/print ", 0) == 0) {
        auto& out = request.rfind(path + "/drive ", 0) == 0 ? drive : print;
        write(peer, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + acceptKey(header(request, "Sec-WebSocket-Key")) + "\r\n\r\n");
        sockets.emplace_back([peer, &out] { serve(peer, out); });
      } else { write(peer, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); closesocket(peer); }
    }
  }
};
// Waits until [done] or [ms]; false when the time ran out.
template<class Done> bool waitFor(Done done, DWORD ms) { const auto until = GetTickCount64() + ms; while (!done()) { if (GetTickCount64() >= until) return false; Sleep(1); } return true; }
}
int main() {
  try {
    FakeBroker broker;
    host::Credentials credentials; credentials.origin = host::wide(broker.origin()); credentials.httpConsentOrigin = credentials.origin;
    credentials.token = "synthetic-side-channel-token-not-a-real-host";
    const auto base = "ws://127.0.0.1:" + std::to_string(broker.port) + "/api/v1/hosts/sessions/" + testSession;
    // A copy to the shared folder: drive writes of 256 KiB (drive_protocol.hpp chunkBytes), a few in flight, as the
    // queue allows them, and a text message among them.
    constexpr size_t driveMessages = 48, driveBytes = 262144;
    const auto driveMessage = [](size_t k) { std::string value(driveBytes, '\0'); for (size_t n = 0; n < value.size(); ++n) value[n] = char(uint8_t(n * 131 + 7 + k)); return value; };
    {
      host::drive::Channel channel;
      channel.start(credentials, testSession, base + "/drive", [](std::string) {}, [](std::vector<uint8_t>) {}, [] {});
      require(waitFor([&] { return channel.open(); }, 10000), "The drive channel did not open");
      for (size_t k = 0; k < driveMessages; ++k) {
        require(waitFor([&] { return k < broker.drive.count + 4 || !broker.drive.fail().empty() || broker.drive.ended; }, 10000), "The drive socket stopped taking messages");
        if (!broker.drive.fail().empty() || broker.drive.ended) break;
        const auto value = driveMessage(k);
        require(channel.sendBinary(std::vector<uint8_t>(value.begin(), value.end())), "The drive channel refused a write");
        if (k == driveMessages / 2) require(channel.send("{\"type\":\"drive.ping\"}"), "The drive channel refused a text message");
      }
      waitFor([&] { return broker.drive.count >= driveMessages + 1 || !broker.drive.fail().empty() || broker.drive.ended; }, 10000);
      channel.stop();
    }
    require(broker.drive.fail().empty(), "Drive socket: " + broker.drive.fail());
    require(broker.drive.largest <= host::webSocketFragmentBytes, "A drive message left as one frame of " + std::to_string(broker.drive.largest.load()) + " bytes");
    require(broker.drive.count == driveMessages + 1, "Not every drive message arrived (" + std::to_string(broker.drive.count.load()) + ")");
    {
      std::lock_guard lock(broker.drive.mutex); size_t binary = 0;
      for (const auto& value : broker.drive.messages) {
        if (value == "{\"type\":\"drive.ping\"}") continue;
        require(value == driveMessage(binary), "Drive message " + std::to_string(binary) + " arrived changed or out of order"); ++binary;
      }
      require(binary == driveMessages, "A drive write was lost");
    }
    require(broker.drive.pongs > 0, "No ping was answered while the drive wrote (the race was not exercised)");
    // A printed document: print.job chunks of about 175 KB of JSON text (under PrintChannel::maximumSend).
    constexpr size_t printMessages = 24;
    const auto printMessage = [](size_t k) { return "{\"type\":\"print.job.chunk\",\"n\":" + std::to_string(k) + ",\"data\":\"" + std::string(175000, char('A' + k % 26)) + "\"}"; };
    {
      host::PrintChannel channel;
      channel.start(credentials, testSession, base + "/print", [](const std::string&) {});
      for (size_t k = 0; k < printMessages; ++k) {
        require(waitFor([&] { return channel.trySend(printMessage(k)) || !broker.print.fail().empty() || broker.print.ended; }, 10000), "The print channel stopped taking messages");
        if (!broker.print.fail().empty() || broker.print.ended) break;
      }
      waitFor([&] { return broker.print.count >= printMessages || !broker.print.fail().empty() || broker.print.ended; }, 10000);
      channel.stop();
    }
    require(broker.print.fail().empty(), "Print socket: " + broker.print.fail());
    require(broker.print.largest <= host::webSocketFragmentBytes, "A print message left as one frame of " + std::to_string(broker.print.largest.load()) + " bytes");
    require(broker.print.count == printMessages, "Not every print message arrived (" + std::to_string(broker.print.count.load()) + ")");
    { std::lock_guard lock(broker.print.mutex); for (size_t k = 0; k < printMessages; ++k) require(broker.print.messages[k] == printMessage(k), "Print message " + std::to_string(k) + " arrived changed or out of order"); }
    require(broker.print.pongs > 0, "No ping was answered while printing (the race was not exercised)");
    std::cout << "{\"checks\":" << checks << ",\"driveMessages\":" << broker.drive.count << ",\"driveFrames\":" << broker.drive.frames << ",\"drivePongs\":" << broker.drive.pongs
              << ",\"printMessages\":" << broker.print.count << ",\"printFrames\":" << broker.print.frames << ",\"printPongs\":" << broker.print.pongs
              << ",\"largestFrame\":" << std::max(broker.drive.largest.load(), broker.print.largest.load()) << ",\"network\":\"loopback, no TLS\"}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
