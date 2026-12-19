// card-watch-v1 (card_watch.hpp): the counts inside a pause, when a record is written, and the real counters of this
// PC's card while datagrams go out. The card is read, nothing on the network is changed.
#include "card_watch.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
#pragma comment(lib, "ws2_32.lib")

namespace {
int passed = 0;
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); ++passed; }
using host::CardGap; using host::CardHistory; using host::CardSample; using host::CardWatch;
constexpr uint64_t ms = 1000;

void history() {
  CardHistory history;
  // Every 200 ms: 20 packets and 24,000 bytes in, 100 and 120,000 out; from 2.0 to 3.4 s only other programs' 3 in.
  CardSample s; s.type = 6;
  for (uint64_t at = 200 * ms; at <= 6000 * ms; at += 200 * ms) {
    const bool dark = at > 2000 * ms && at <= 3400 * ms;
    s.atUs = at; s.packetsIn += dark ? 3 : 20; s.bytesIn += dark ? 1800 : 24000; s.packetsOut += 100; s.bytesOut += 120000; s.ownOut += 90; s.ownIn += dark ? 0 : 2; s.lost += dark ? 1 : 0;
    history.add(s);
  }
  const auto gap = history.between(2100 * ms, 3500 * ms);  // samples 2.2 to 3.4 s
  require(gap && *gap == CardGap{1200, 18, 600, 10, 703, 0, 540, 6, 6}, "The counts inside the pause are not its own");
  require(!history.between(2100 * ms, 2500 * ms) && !history.between(7000 * ms, 9000 * ms), "Two samples, or none, made a record");
  // A card that was replaced (a tunnel came up) has counters of its own.
  s.type = 131; s.atUs = 6200 * ms; history.add(s);
  require(!history.between(5000 * ms, 6300 * ms), "The counters of two cards were subtracted");
  // A counter that started again is nothing, not four billion.
  CardHistory again; s = {}; s.packetsIn = 500; again.add(s); s.atUs = 400 * ms; s.packetsIn = 20; s.packetsOut = 7; again.add(s);
  const auto restarted = again.between(0, 500 * ms); require(restarted && restarted->packetsIn == 0 && restarted->packetsOut == 7, "A counter that started again was read as traffic");
  CardHistory many; for (int n = 0; n < 1000; ++n) { s.atUs = uint64_t(n) * 200 * ms; many.add(s); } require(!many.between(0, 100000 * ms) && many.between(190000 * ms, 200000 * ms), "Old samples were kept");
}

struct Records { std::mutex mutex; std::vector<CardGap> rows; size_t count() { std::lock_guard lock(mutex); return rows.size(); } };
bool until(const std::function<bool()>& done, int milliseconds) { for (int n = 0; n < milliseconds / 10; ++n) { if (done()) return true; Sleep(10); } return done(); }

void watching() {
  // The clock runs ten times as fast as the thread samples, so a pause of 2 s of it is a moment here.
  auto clock = std::make_shared<std::atomic<uint64_t>>(1000000); auto reads = std::make_shared<std::atomic<int>>(0); auto records = std::make_shared<Records>();
  {
    CardWatch watch([clock] { return clock->load(); }, [records](const CardGap& row) { std::lock_guard lock(records->mutex); records->rows.push_back(row); });
    watch.paused(500000); require(records->count() == 0, "A watch that never began wrote a record");
    watch.begin([clock, reads] { ++*reads; clock->fetch_add(400 * ms); CardSample s; s.type = 71; s.packetsOut = uint64_t(*reads) * 10; return std::optional(s); });
    watch.begin([]() -> std::optional<CardSample> { throw std::runtime_error("began twice"); });
    require(until([&] { return *reads >= 6; }, 5000), "The card was not read every 200 ms");
    for (int n = 0; n < 5; ++n) watch.sent(); watch.received();
    watch.paused(2000000); require(until([&] { return records->count() == 1; }, 2000), "A pause left no record");
    { std::lock_guard lock(records->mutex); const auto& row = records->rows[0]; require(row.milliseconds >= 1200 && row.packetsOut >= 30 && row.type == 71, "The record is not of that pause"); }
    const int then = *reads; watch.paused(1000000); Sleep(100); require(records->count() == 1, "Two records within ten seconds");
    clock->fetch_add(11000000); require(until([&] { return *reads >= then + 5; }, 5000), "The watch stopped after a record");
    watch.paused(1500000); require(until([&] { return records->count() == 2; }, 2000), "The next pause left no record");
    watch.stop(); Sleep(50); const int stopped = *reads; Sleep(500); require(*reads == stopped, "A stopped watch went on reading"); watch.paused(1000000);
  }
  // A card that cannot be read leaves no record and no crash; one that never answers holds nobody up.
  auto records2 = std::make_shared<Records>(); const auto stuck = std::make_shared<HANDLE>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  { CardWatch none([clock] { return clock->load(); }, [records2](const CardGap&) { std::lock_guard lock(records2->mutex); records2->rows.push_back({}); });
    none.begin([]() -> std::optional<CardSample> { return std::nullopt; }); Sleep(500); none.paused(2000000); Sleep(100); require(records2->count() == 0, "No counters made a record"); }
  const auto began = GetTickCount64();
  { CardWatch held([clock] { return clock->load(); }, [](const CardGap&) {}); held.begin([stuck]() -> std::optional<CardSample> { WaitForSingleObject(*stuck, 10000); return std::nullopt; }); Sleep(400); held.paused(1000000); }
  require(GetTickCount64() - began < 2000, "A driver that does not answer held up the leg"); SetEvent(*stuck); Sleep(50);
}

// This PC's own card: the counters move by what is sent through it.
void real() {
  WSADATA data{}; require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock");
  sockaddr_in far_{}; far_.sin_family = AF_INET; far_.sin_port = htons(9); inet_pton(AF_INET, "192.0.2.1", &far_.sin_addr);  // TEST-NET-1: routed out, answered by nobody
  const auto index = host::cardTowards(far_); if (!index) { std::printf("{\"kind\":\"card-watch-real\",\"card\":false}\n"); WSACleanup(); return; }
  const auto before = host::readCard(*index); require(before.has_value(), "This PC's card could not be read");
  const SOCKET socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); char bytes[1000]{}; int sent = 0;
  for (int n = 0; n < 50; ++n) sent += sendto(socket_, bytes, sizeof(bytes), 0, reinterpret_cast<const sockaddr*>(&far_), sizeof(far_)) == sizeof(bytes);
  closesocket(socket_); Sleep(300);
  LARGE_INTEGER frequency{}, from{}, to{}; QueryPerformanceFrequency(&frequency); QueryPerformanceCounter(&from);
  std::optional<CardSample> after; for (int n = 0; n < 100; ++n) after = host::readCard(*index);
  QueryPerformanceCounter(&to); const double each = double(to.QuadPart - from.QuadPart) * 1e6 / double(frequency.QuadPart) / 100;
  require(after && after->packetsOut >= before->packetsOut + uint64_t(sent) * 9 / 10 && after->bytesOut >= before->bytesOut + uint64_t(sent) * 900, "The card's counters did not move with what was sent");
  std::printf("{\"kind\":\"card-watch-real\",\"card\":true,\"type\":%u,\"sent\":%d,\"packetsOut\":%llu,\"readUs\":%.1f}\n", after->type, sent, (unsigned long long)(after->packetsOut - before->packetsOut), each);
  WSACleanup();
}
}

int main() {
  try { history(); watching(); real(); std::printf("{\"kind\":\"card-watch\",\"passed\":%d}\n", passed); return 0; }
  catch (const std::exception& error) { std::fprintf(stderr, "card watch check failed: %s\n", error.what()); return 1; }
}
