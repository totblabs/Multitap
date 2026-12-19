#pragma once
// card-watch-v1: what this PC's network card did while no report of the client came.
//
// A pause of the path (hostAction 271 stage 3, udp_path_pause.hpp) says for how long nothing was heard and nothing about
// where it was held. Field 2026-12-19: one desktop's pictures stood 1 to 3 s again and again for half an hour, another
// one on the same relay to the same client had none in those minutes, and the desktop itself captured and coded on
// time. Left were the programs between the socket and the card (a firewall or a security agent), the card, or what it
// is plugged into, and no record could tell them apart. The card's own counters can:
//   - packets came in and went out at the card as before: they were held between it and the socket, on this PC;
//   - almost none came in though ours went out: the network beyond the card;
//   - ours did not even go out: this PC's sending side;
//   - hundreds of megabits from other programs: the link was full.
//
// The card that leads to the relay is read every samplesUs while the leg runs, on a thread of its own (a driver that
// does not answer holds up only that thread), and a pause that ended asks for one record: hostAction 284,
//   `expected`     the milliseconds inside the pause that the counts cover (its first and last samples)
//   `items`        packets the card took in, `stale` packets it sent
//   `kib`          KiB it took in, `format` KiB it sent
//   `missingOwned` datagrams this leg read in that time, `missing` datagrams it gave to Windows
//   `dropped`      packets the card discarded or counted as errors, both ways
//   `cause`        the card's type (IF_TYPE_*: 6 Ethernet, 71 wireless, 131 and 53 a tunnel)
// At most one row every 10 s a leg.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#pragma comment(lib, "iphlpapi.lib")

namespace host {
inline constexpr uint32_t cardWatchAction = 284;
struct CardSample { uint64_t atUs = 0, packetsIn = 0, packetsOut = 0, bytesIn = 0, bytesOut = 0, lost = 0; uint32_t ownIn = 0, ownOut = 0, type = 0; };
struct CardGap { uint32_t milliseconds = 0, packetsIn = 0, packetsOut = 0, kibIn = 0, kibOut = 0, ownIn = 0, ownOut = 0, lost = 0, type = 0; bool operator==(const CardGap&) const = default; };
// Pure: the samples of the last while and what happened between two times, counted from the first sample inside them to
// the last, so that nothing from before or after the pause is in it.
class CardHistory {
 public:
  static constexpr size_t kept = 100;
  static constexpr uint64_t leastUs = 300000;
  void add(const CardSample& sample) { samples_.push_back(sample); if (samples_.size() > kept) samples_.pop_front(); }
  std::optional<CardGap> between(uint64_t fromUs, uint64_t toUs) const {
    const CardSample *first = nullptr, *last = nullptr;
    for (const auto& s : samples_) if (s.atUs >= fromUs && s.atUs <= toUs) { if (!first) first = &s; last = &s; }
    if (!first || last->atUs - first->atUs < leastUs || last->type != first->type) return std::nullopt;
    const auto grown = [](uint64_t now, uint64_t then) { return uint32_t(std::min<uint64_t>(now > then ? now - then : 0, 0x7fffffff)); };
    return CardGap{uint32_t((last->atUs - first->atUs) / 1000), grown(last->packetsIn, first->packetsIn), grown(last->packetsOut, first->packetsOut),
      grown(last->bytesIn, first->bytesIn) / 1024, grown(last->bytesOut, first->bytesOut) / 1024, last->ownIn - first->ownIn, last->ownOut - first->ownOut, grown(last->lost, first->lost), last->type};
  }
 private:
  std::deque<CardSample> samples_;
};
// The counters of the card that leads to an address; nothing when Windows has none for it.
inline std::optional<CardSample> readCard(NET_IFINDEX index) {
  MIB_IF_ROW2 row{}; row.InterfaceIndex = index;
  if (GetIfEntry2(&row) != NO_ERROR) return std::nullopt;
  return CardSample{0, row.InUcastPkts + row.InNUcastPkts, row.OutUcastPkts + row.OutNUcastPkts, row.InOctets, row.OutOctets, row.InDiscards + row.InErrors + row.OutDiscards + row.OutErrors, 0, 0, uint32_t(row.Type)};
}
inline std::optional<NET_IFINDEX> cardTowards(const sockaddr_in& address) {
  DWORD index = 0; if (GetBestInterface(address.sin_addr.s_addr, &index) != NO_ERROR) return std::nullopt;
  return NET_IFINDEX(index);
}
class CardWatch {
 public:
  using Read = std::function<std::optional<CardSample>()>;
  using Clock = std::function<uint64_t()>;
  using Record = std::function<void(const CardGap&)>;  // on the watch's own thread; it must not hold anything of the session
  static constexpr uint64_t samplesUs = 200000, recordUs = 10000000;
  CardWatch(Clock clock, Record record) : state_(std::make_shared<State>()) { state_->clock = std::move(clock); state_->record = std::move(record); }
  ~CardWatch() { stop(); }
  CardWatch(const CardWatch&) = delete; CardWatch& operator=(const CardWatch&) = delete;
  // Once, when the leg knows its relay. Detached: the thread holds this state only, so a driver that never answers
  // keeps neither the leg nor the service from ending.
  void begin(Read read) noexcept {
    try {
      std::lock_guard lock(state_->mutex); if (state_->began || !state_->record) return;
      state_->began = true; state_->read = std::move(read);
      std::thread([state = state_] { run(*state); }).detach();
    } catch (...) { }
  }
  void sent() noexcept { state_->ownOut.fetch_add(1, std::memory_order_relaxed); }
  void received() noexcept { state_->ownIn.fetch_add(1, std::memory_order_relaxed); }
  // A pause of the path that just ended, this long.
  void paused(uint64_t lastedUs) noexcept {
    try { { std::lock_guard lock(state_->mutex); if (!state_->began || state_->stopped) return; const uint64_t now = state_->clock(); state_->gap = {now > lastedUs ? now - lastedUs : 0, now}; } state_->wake.notify_all(); } catch (...) { }
  }
  void stop() noexcept { try { { std::lock_guard lock(state_->mutex); state_->stopped = true; } state_->wake.notify_all(); } catch (...) { } }
 private:
  struct Gap { uint64_t fromUs = 0, toUs = 0; };
  struct State {
    std::mutex mutex; std::condition_variable wake; bool began = false, stopped = false; std::optional<Gap> gap;
    Clock clock; Read read; Record record; std::atomic<uint32_t> ownIn{0}, ownOut{0};
  };
  static void run(State& state) noexcept {
    try {
      CardHistory history; uint64_t recordedUs = 0;
      for (;;) {
        std::optional<Gap> gap;
        {
          std::unique_lock lock(state.mutex);
          state.wake.wait_for(lock, std::chrono::microseconds(samplesUs), [&] { return state.stopped || state.gap; });
          if (state.stopped) return;
          gap = std::exchange(state.gap, std::nullopt);
        }
        if (gap) {
          if (recordedUs && gap->toUs - recordedUs < recordUs) continue;
          if (const auto row = history.between(gap->fromUs, gap->toUs)) { recordedUs = gap->toUs; state.record(*row); }
          continue;
        }
        // Stamped before it is read, with the leg's own counts of that moment.
        const uint64_t at = state.clock(); const uint32_t in = state.ownIn.load(std::memory_order_relaxed), out = state.ownOut.load(std::memory_order_relaxed);
        if (auto sample = state.read()) { sample->atUs = at; sample->ownIn = in; sample->ownOut = out; history.add(*sample); }
      }
    } catch (...) { }
  }
  std::shared_ptr<State> state_;
};
}
