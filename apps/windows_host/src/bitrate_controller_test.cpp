// BitrateController on a simulated relay path (no network, no encoder, no
// sleeping): CBR-like encoder with a measured-style rate lag, 1.5 Mbps PCM
// audio, a host send queue (128 packets / 8 MiB, as Agent::enqueue for an
// adaptive session; fixed sessions keep 32), a FIFO
// bottleneck with propagation delay (the relay->client leg, 8 MiB relay
// limit), client arrival feedback every 100 ms on its own drifting clock, and
// 5 ms target delivery to the encoder. It asserts bounded queueing delay,
// convergence near capacity, quick backoff, no oscillation storm, bursts that
// are not congestion, and a stable rate on an idle desktop. A simulation, not a
// real relay/VM measurement.
#include "bitrate_controller.hpp"
#include "office_rate_record.hpp"
#include "path_edge_record.hpp"
#include "path_frame_rate.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using host::BitrateArrival;
using host::BitrateController;
void require(bool value, const std::string& reason) { if (!value) throw std::runtime_error(reason); }
constexpr uint64_t ms = 1000, second = 1000000;
bool traceRequested = false;

// light: typing / cursor-sized updates at 30 fps whose size does not depend on
// the target (application-limited, ~2.5 Mbps).
enum class Content { motion, idle, pages, light };
struct Scenario {
  std::string name;
  uint64_t durationUs = 40 * second;
  std::function<double(uint64_t)> capacity = [](uint64_t) { return 30e6; };  // bottleneck bps
  std::function<double(uint64_t)> hostLeg = [](uint64_t) { return 1e9; };  // VM -> relay bps
  uint64_t propagationUs = 20 * ms;
  std::function<Content(uint64_t)> content = [](uint64_t) { return Content::motion; };
  uint64_t pageEveryUs = 4 * second;
  int width = 1920, height = 1080, fps = 60, start = 20000000, maximum = 100000000;
  uint64_t stallEveryUs = 0, stallUs = 0;   // periodic link stalls (Wi-Fi scan)
  double spikeProbability = 0; uint64_t spikeUs = 0;  // single delayed packets (head-of-line)
  uint64_t feedbackStopsAtUs = UINT64_MAX, feedbackResumesAtUs = UINT64_MAX;  // the client is silent in between
  int encoderFloor = 0;  // the encoder never emits less (content at its quantiser limit)
  unsigned seed = 7;
};
struct Packet { uint64_t producedUs = 0, pts = 0, hostDoneUs = 0, exitUs = 0, arrivalUs = 0; size_t bytes = 0; bool video = false; };
struct Result {
  std::vector<std::pair<uint64_t, int>> targets;     // sampled every 100 ms
  std::vector<std::pair<uint64_t, double>> delays;   // video frame one-way delay above propagation (ms)
  std::vector<uint64_t> decreases, increases;
  std::vector<std::pair<uint64_t, size_t>> arrivedVideo;
  size_t hostOverflow = 0, relayOverflow = 0;
  int finalTarget = 0;
  double targetMean(uint64_t from, uint64_t to) const { double sum = 0; size_t n = 0; for (const auto& [at, value] : targets) if (at >= from && at < to) { sum += value; ++n; } return n ? sum / n : 0; }
  int targetMin(uint64_t from, uint64_t to) const { int value = INT32_MAX; for (const auto& [at, t] : targets) if (at >= from && at < to) value = std::min(value, t); return value; }
  int targetMax(uint64_t from, uint64_t to) const { int value = 0; for (const auto& [at, t] : targets) if (at >= from && at < to) value = std::max(value, t); return value; }
  int targetAt(uint64_t at) const { int value = 0; for (const auto& [when, t] : targets) if (when <= at) value = t; return value; }
  double delayPercentile(uint64_t from, uint64_t to, double fraction) const {
    std::vector<double> values; for (const auto& [at, d] : delays) if (at >= from && at < to) values.push_back(d);
    if (values.empty()) return 0; std::sort(values.begin(), values.end()); return values[std::min(values.size() - 1, size_t(fraction * double(values.size())))];
  }
  size_t count(const std::vector<uint64_t>& events, uint64_t from, uint64_t to) const { return size_t(std::count_if(events.begin(), events.end(), [&](uint64_t at) { return at >= from && at < to; })); }
  double videoMbps(uint64_t from, uint64_t to) const { double bytes = 0; for (const auto& [at, b] : arrivedVideo) if (at >= from && at < to) bytes += double(b); return bytes * 8 / double(to - from); }
};

Result simulate(const Scenario& s) {
  Result result;
  std::mt19937 random(s.seed); std::uniform_real_distribution<double> unit(0, 1);
  BitrateController controller(s.start, s.maximum, s.fps);
  if (const auto value = controller.geometry(s.width, s.height, s.fps)) (void)value;
  int applied = controller.target(); double effective = double(applied) / 8 / s.fps;
  std::deque<std::pair<uint64_t, int>> deliveries;  // target -> encoder after 5 ms
  std::deque<Packet> hostQueue, bottleneck; std::deque<std::pair<uint64_t, size_t>> writes;
  size_t hostQueuedBytes = 0, bottleneckBytes = 0;
  uint64_t hostBusyUs = 0, bottleneckBusyUs = 0, lastArrivalUs = 0;
  std::deque<Packet> inFlight;  // left the bottleneck, not yet arrived
  struct Feedback { uint64_t dueUs; std::vector<BitrateArrival> frames; uint64_t bytes, intervalUs, relayQueued; };
  std::deque<Feedback> uplink; std::vector<BitrateArrival> frames; uint64_t feedbackBytes = 0, lastReportUs = 0;
  const auto clientClock = [](uint64_t at) { return uint64_t(double(at) * (1 + 40e-6)) + 987654321ull; };
  int published = applied; uint64_t nextTick = 0, nextFrame = 0, nextAudio = 0, lastPageUs = 0; int frameIndex = 0, refinementLeft = 0;
  bool pageArmed = false;
  const auto decision = [&](uint64_t now, std::optional<int> value) {
    if (!value) return;
    if (*value < published) result.decreases.push_back(now); else if (*value > published) result.increases.push_back(now);
    published = *value; deliveries.push_back({now + 5 * ms, *value});
  };
  const auto produce = [&](uint64_t now, size_t bytes, bool video) {
    Packet packet; packet.producedUs = now; packet.pts = now; packet.bytes = bytes; packet.video = video;
    if (hostQueue.size() >= host::adaptiveHostQueuePackets || hostQueuedBytes + bytes > 8 * 1024 * 1024) { ++result.hostOverflow; return; }
    controller.sent(now, video, 0, packet.pts, bytes);
    hostQueue.push_back(packet); hostQueuedBytes += bytes;
    // Agent::enqueue also reports the queue (the send loop may be blocked in a write).
    decision(now, controller.local(now, now - hostQueue.front().producedUs, hostQueuedBytes, hostQueue.size()));
  };
  for (uint64_t now = 0; now <= s.durationUs; now += 250) {
    while (!deliveries.empty() && deliveries.front().first <= now) { applied = deliveries.front().second; deliveries.pop_front(); }
    // Encoder: CBR budget with the lag measured on the MFT (a few frames).
    if (now >= nextFrame) {
      nextFrame = uint64_t(++frameIndex) * second / s.fps;
      const double budget = std::max(double(applied), double(s.encoderFloor)) / 8 / s.fps;
      effective += 0.35 * (budget - effective);
      const auto content = s.content(now);
      size_t bytes = 0;
      if (frameIndex == 1) bytes = size_t(16 * budget);  // IDR (measured 1080p text page: 16x at 20 Mbps)
      else if (content == Content::motion) bytes = size_t(effective * (0.85 + 0.3 * unit(random)));
      else if (content == Content::pages && now - lastPageUs >= s.pageEveryUs && (pageArmed || now >= s.pageEveryUs)) { lastPageUs = now; bytes = size_t(32 * budget); refinementLeft = 90; pageArmed = true; }
      else if (refinementLeft > 0) { --refinementLeft; bytes = size_t(effective * (0.9 + 0.2 * unit(random))); }
      else if (content == Content::light) { if (frameIndex % 2 == 0) bytes = size_t(std::min(effective, 10500 * (0.5 + unit(random)))); }
      else if (frameIndex % s.fps == 0) bytes = 1500;  // 1 s refresh of an unchanged desktop
      if (bytes) produce(now, bytes, true);
    }
    if (now >= nextAudio) { nextAudio += 10 * ms; produce(now, 1920, false); }
    // Host send loop: one write at a time at the host-leg rate.
    while (!writes.empty() && writes.front().first <= now) { controller.written(now, writes.front().second); writes.pop_front(); }
    while (!hostQueue.empty() && hostBusyUs <= now) {
      auto packet = hostQueue.front();
      decision(now, controller.local(now, now - packet.producedUs, hostQueuedBytes, hostQueue.size()));
      hostQueue.pop_front(); hostQueuedBytes -= packet.bytes;
      packet.hostDoneUs = std::max(now, hostBusyUs) + uint64_t(double(packet.bytes) * 8 * 1e6 / s.hostLeg(now));
      hostBusyUs = packet.hostDoneUs; writes.push_back({packet.hostDoneUs, packet.bytes});
      // Bottleneck FIFO (relay -> client).
      const double capacity = s.capacity(packet.hostDoneUs);
      uint64_t exit = std::max(packet.hostDoneUs, bottleneckBusyUs) + uint64_t(double(packet.bytes) * 8 * 1e6 / capacity);
      if (s.stallEveryUs && exit % s.stallEveryUs < s.stallUs) exit += s.stallUs - exit % s.stallEveryUs;
      bottleneckBusyUs = exit; packet.exitUs = exit;
      uint64_t arrival = exit + s.propagationUs + (unit(random) < s.spikeProbability ? s.spikeUs : 0);
      arrival = std::max(arrival, lastArrivalUs); lastArrivalUs = arrival; packet.arrivalUs = arrival;
      bottleneck.push_back(packet); bottleneckBytes += packet.bytes;
    }
    while (!bottleneck.empty() && bottleneck.front().hostDoneUs <= now && bottleneck.front().exitUs <= now) { bottleneckBytes -= bottleneck.front().bytes; inFlight.push_back(bottleneck.front()); bottleneck.pop_front(); }
    // The relay's untransmitted backlog (its socket drains bytes progressively,
    // also inside one large message).
    uint64_t relayBacklog = 0;
    for (const auto& packet : bottleneck) {
      if (packet.hostDoneUs > now) break;
      const double remaining = double(packet.exitUs - now) * s.capacity(now) / 8e6;
      relayBacklog += uint64_t(std::min(double(packet.bytes), std::max(0.0, remaining)));
    }
    if (relayBacklog > 8 * 1024 * 1024) ++result.relayOverflow;
    // Client receive.
    while (!inFlight.empty() && inFlight.front().arrivalUs <= now) {
      const auto& packet = inFlight.front(); feedbackBytes += packet.bytes;
      if (packet.video) {
        frames.push_back({packet.pts, clientClock(packet.arrivalUs)}); result.arrivedVideo.push_back({packet.arrivalUs, packet.bytes});
        result.delays.push_back({packet.producedUs, double(packet.arrivalUs - packet.producedUs - s.propagationUs) / 1000});
      }
      inFlight.pop_front();
    }
    if (now - lastReportUs >= 100 * ms) {
      if (now < s.feedbackStopsAtUs || now >= s.feedbackResumesAtUs) {
        if (frames.size() > 64) frames.erase(frames.begin(), frames.end() - 64);
        uplink.push_back({now + s.propagationUs + 2 * ms, frames, feedbackBytes, now - lastReportUs, relayBacklog});
      }
      frames.clear(); feedbackBytes = 0; lastReportUs = now;
    }
    while (!uplink.empty() && uplink.front().dueUs <= now) {
      const auto& f = uplink.front();
      decision(now, controller.feedback(now, 0, f.frames, f.bytes, f.intervalUs, f.relayQueued)); uplink.pop_front();
    }
    if (now >= nextTick) { nextTick += 100 * ms; decision(now, controller.tick(now)); result.targets.push_back({now, controller.target()});
      if (traceRequested) std::cout << s.name << " t=" << now / 1000 << " target=" << controller.target() / 1e6 << " applied=" << applied / 1e6 << " standing=" << controller.standingDelayMs(now) << " excess=" << controller.standingExcessMs() << " delivered=" << controller.deliveredKbps() / 1000 << " host=" << hostQueue.size() << " relayKB=" << relayBacklog / 1024 << "\n"; }
  }
  result.finalTarget = controller.target();
  return result;
}

void print(const Scenario& s, const Result& r, uint64_t from, uint64_t to) {
  std::cout << std::fixed << std::setprecision(2) << "{\"kind\":\"bitrate-controller-sim\",\"scenario\":\"" << s.name << "\",\"windowS\":[" << from / second << ',' << to / second
            << "],\"targetMeanMbps\":" << r.targetMean(from, to) / 1e6 << ",\"targetMinMbps\":" << r.targetMin(from, to) / 1e6 << ",\"targetMaxMbps\":" << r.targetMax(from, to) / 1e6
            << ",\"videoDeliveredMbps\":" << r.videoMbps(from, to) << ",\"delayP50Ms\":" << r.delayPercentile(from, to, .5) << ",\"delayP95Ms\":" << r.delayPercentile(from, to, .95)
            << ",\"delayMaxMs\":" << r.delayPercentile(from, to, 1) << ",\"decreases\":" << r.count(r.decreases, from, to) << ",\"increases\":" << r.count(r.increases, from, to)
            << ",\"hostOverflow\":" << r.hostOverflow << ",\"relayOverflow\":" << r.relayOverflow << ",\"finalTargetMbps\":" << r.finalTarget / 1e6 << "}\n";
}

// UDP loss patterns, 100 ms FEEDBACK as the client sends it: datagrams received and given
// up. `capacity` is a policer or a shallow queue: the excess over it, repairs included,
// is given up. `extra` is loss no rate changes (a radio, a blackout). The round trip stays
// 20 ms, so only the loss rule acts. A simulation, not a network measurement.
struct LossRun {
  std::vector<double> mbps; std::vector<double> loss; int cuts = 0, raises = 0; uint64_t firstCutMs = 0;
  double mean(int from, int to) const { double s = 0; for (int n = from; n < to; ++n) s += mbps[size_t(n)]; return s / std::max(1, to - from); }
  double lossyShare(int from, int to) const { int n = 0; for (int k = from; k < to; ++k) n += loss[size_t(k)] >= 0.02; return double(n) / std::max(1, to - from); }
  double lowest(int from, int to) const { return *std::min_element(mbps.begin() + from, mbps.begin() + to); }
  double highest(int from, int to) const { return *std::max_element(mbps.begin() + from, mbps.begin() + to); }
};
LossRun lossRun(const std::function<double(int)>& capacity, const std::function<double(int)>& extra, int reports, int start = 40000000) {
  BitrateController c(start, 100000000); c.geometry(1920, 1080, 60); c.pathChanged();
  uint64_t now = second, pts = 0; LossRun r;
  for (int n = 0; n < reports; ++n) {
    for (int f = 0; f < 6; ++f) { now += 16667; c.sent(now, true, 1, pts += 16667, size_t(double(c.target()) / 8 / 60)); }
    const double rate = c.target(), datagrams = std::round(rate * 0.1 / 8 / 1167);
    const double loss = std::min(1.0, std::max(0.0, 1 - capacity(n) / rate) + extra(n));
    const auto lost = uint64_t(std::lround(datagrams * loss));
    const int before = c.target();
    if (const auto value = c.udpFeedback(now, 20000, uint64_t(datagrams) - lost, lost)) { if (*value < before) { ++r.cuts; if (!r.firstCutMs) r.firstCutMs = uint64_t(n + 1) * 100; } else ++r.raises; }
    r.mbps.push_back(c.target() / 1e6); r.loss.push_back(loss);
    if (traceRequested) std::cout << "{\"trace\":" << n << ",\"mbps\":" << c.target() / 1e6 << ",\"loss\":" << loss << ",\"limited\":" << c.encoderLimited() << "}\n";
  }
  return r;
}
void udpLossPatterns() {
  const auto none = [](int) { return 0.0; };
  const auto print = [](const char* name, const LossRun& r, int from, int to) {
    std::cout << std::fixed << std::setprecision(2) << "{\"kind\":\"bitrate-udp-loss\",\"case\":\"" << name << "\",\"windowS\":[" << from / 10 << ',' << to / 10 << "],\"meanMbps\":" << r.mean(from, to)
              << ",\"minMbps\":" << r.lowest(from, to) << ",\"maxMbps\":" << r.highest(from, to) << ",\"reportsWith2PctLoss\":" << r.lossyShare(from, to) << ",\"cuts\":" << r.cuts << ",\"firstCutMs\":" << r.firstCutMs << ",\"simulated\":true}\n";
  };
  {  // A 30 Mbps policer under a 40 Mbps start: one cut that fits, then no sawtooth.
    const auto r = lossRun([](int) { return 30e6; }, none, 300); print("policer-30-start-40", r, 20, 300);
    require(r.firstCutMs <= 100 && r.mbps[1] <= 31, "UDP loss: an overload was not cut within 200 ms to the capacity");
    // A policer gives no delay signal, so probing finds it by loss: a shallow sawtooth, not a storm.
    require(r.lossyShare(20, 300) <= 0.1 && r.mean(20, 300) >= 0.9 * 30 && r.cuts <= 20 && r.highest(20, 300) <= 1.1 * r.lowest(20, 300), "UDP loss: it oscillated into the policer");
  }
  {  // Capacity falls from 60 to 25 Mbps under a running stream.
    const auto r = lossRun([](int n) { return n < 100 ? 60e6 : 25e6; }, none, 400); print("capacity-60-to-25", r, 110, 400);
    require(r.mbps[108] <= 25.5 && r.lossyShare(110, 400) <= 0.1 && r.mean(110, 400) >= 0.85 * 25, "UDP loss: a capacity drop was not followed within a second, or not stably");
  }
  {  // 3 % given up whatever the rate: one cut, then the rate holds.
    const auto r = lossRun([](int) { return 1e9; }, [](int) { return 0.03; }, 300); print("rate-independent-3pct", r, 0, 300);
    require(r.cuts == 1 && r.lowest(10, 300) >= 0.85 * 40, "UDP loss: loss no rate changes ratcheted the rate down");
  }
  {  // One 100 ms blackout: one cut of at most 15 %, and the rate comes back.
    const auto r = lossRun([](int) { return 1e9; }, [](int n) { return n == 100 ? 1.0 : 0.0; }, 300); print("blackout-100ms", r, 95, 300);
    require(r.lowest(95, 300) >= 0.85 * r.mbps[99] - 0.1 && r.mbps[200] >= r.mbps[99], "UDP loss: a blackout cut deeply or for long");
  }
  {  // Ten minutes on a 40 Mbps link from a 20 Mbps start (field 2026-11-20: a game on a
     // local PC, UDP; bursts of 0.6 s freezes every ~3 minutes when the target rose to
     // 69-79 Mbps over a path that carried 35-45). Every report with a datagram given up
     // costs a frame and a recovery: count them over the steady part.
    const auto r = lossRun([](int) { return 40e6; }, none, 6000, 20000000); print("link-40-ten-minutes", r, 600, 6000);
    int lossy = 0, episodes = 0; bool in = false;
    for (int n = 600; n < 6000; ++n) { const bool any = r.loss[size_t(n)] > 0; lossy += any; if (any && !in) ++episodes; in = any; }
    std::cout << "{\"kind\":\"bitrate-udp-loss\",\"case\":\"link-40-ten-minutes-detail\",\"reportsWithLoss\":" << lossy << ",\"lossEpisodes\":" << episodes << ",\"maxMbps\":" << r.highest(600, 6000) << ",\"simulated\":true}\n";
    // Before the remembered limit: 245 episodes (one every 2.2 s). Now a try every ~32 s.
    require(episodes <= 40 && r.highest(600, 6000) <= 1.1 * 40 && r.mean(600, 6000) >= 0.85 * 40, "UDP loss: probing kept touching a known limit, or held far below it");
  }
  {  // The path gets better (30 -> 80 Mbps after two minutes): the remembered limit gives way.
    const auto r = lossRun([](int n) { return n < 1200 ? 30e6 : 80e6; }, none, 3000, 20000000); print("link-30-then-80", r, 1200, 3000);
    int reached = -1; for (int n = 1200; n < 3000; ++n) if (r.mbps[size_t(n)] >= 0.9 * 80) { reached = n - 1200; break; }
    std::cout << "{\"kind\":\"bitrate-udp-loss\",\"case\":\"link-30-then-80-detail\",\"reachedTenthsOfSecond\":" << reached << ",\"simulated\":true}\n";
    require(reached >= 0 && reached <= 600 && r.mean(2400, 3000) >= 0.85 * 80, "UDP loss: a better path was not used within a minute");
  }
  {  // The path falls to 20 Mbps for a second under a 100 Mbps stream: cut hard, early.
    const auto r = lossRun([](int n) { return n >= 50 && n < 60 ? 20e6 : 1e9; }, none, 120); print("drop-to-20-for-1s", r, 45, 120);
    require(r.mbps[51] <= 31 && r.mbps[57] <= 21, "UDP loss: a five-fold overload was not cut to it within 600 ms");
  }
}
}

int main(int argc, char** argv) {
  try {
    traceRequested = argc == 2 && std::string(argv[1]) == "--trace";
    constexpr double audio = 1.536e6;
    {
      // Fixed 30 Mbps path: converge near (capacity - audio) with bounded delay.
      Scenario s; s.name = "fixed-30mbps"; s.durationUs = 60 * second;
      const auto r = simulate(s); print(s, r, 15 * second, 60 * second);
      const double video = 30e6 - audio;
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "fixed: queue overflow");
      require(r.targetMean(15 * second, 60 * second) >= 0.65 * video && r.targetMean(15 * second, 60 * second) <= 1.0 * video, "fixed: did not converge near capacity");
      require(r.delayPercentile(15 * second, 60 * second, .5) <= 40 && r.delayPercentile(15 * second, 60 * second, .95) <= 120, "fixed: queueing delay not bounded");
      require(r.count(r.decreases, 15 * second, 60 * second) <= 30, "fixed: oscillation storm");
    }
    {
      // Fast path: ramp from 20 Mbps to the 100 Mbps ceiling, never above it.
      Scenario s; s.name = "fast-200mbps"; s.capacity = [](uint64_t) { return 200e6; }; s.durationUs = 40 * second;
      const auto r = simulate(s); print(s, r, 0, 40 * second);
      require(r.targetMax(0, 40 * second) <= 100000000, "fast: exceeded the negotiated ceiling");
      require(r.targetAt(25 * second) >= 95000000, "fast: did not reach the ceiling within 25 s of motion");
      require(r.delayPercentile(0, 40 * second, .95) <= 60, "fast: queueing on an uncongested path");
      require(r.count(r.decreases, 0, 40 * second) == 0, "fast: decreased on an uncongested path");
    }
    {
      // Sudden drop 60 -> 12 Mbps at 20 s, recovery to 60 at 40 s.
      Scenario s; s.name = "drop-60-12-60"; s.durationUs = 60 * second;
      s.capacity = [](uint64_t at) { return at < 20 * second || at >= 40 * second ? 60e6 : 12e6; };
      const auto r = simulate(s); print(s, r, 20 * second, 40 * second); print(s, r, 40 * second, 60 * second);
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "drop: queue overflow");
      require(r.targetAt(21500 * ms) <= int(12e6 - audio), "drop: no quick backoff below the new capacity");
      require(r.delayPercentile(20 * second, 40 * second, 1) <= 1500, "drop: delay after the drop not bounded");
      require(r.delayPercentile(23 * second, 40 * second, .95) <= 150, "drop: delay did not return near the base");
      require(r.targetMean(23 * second, 40 * second) >= 0.6 * (12e6 - audio), "drop: settled far below the new capacity");
      require(r.targetAt(55 * second) >= 40000000, "drop: did not recover after the capacity returned");
    }
    {
      // RTT spikes: 150 ms stalls every 4 s plus 0.2 % single 120 ms delays.
      Scenario s; s.name = "rtt-spikes-50mbps"; s.durationUs = 60 * second; s.capacity = [](uint64_t) { return 50e6; };
      s.stallEveryUs = 4 * second; s.stallUs = 150 * ms; s.spikeProbability = 0.002; s.spikeUs = 120 * ms;
      const auto r = simulate(s); print(s, r, 15 * second, 60 * second);
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "spikes: queue overflow");
      require(r.targetMean(15 * second, 60 * second) >= 0.5 * (50e6 - audio), "spikes: transient delay collapsed the rate");
      require(r.count(r.decreases, 15 * second, 60 * second) <= 23, "spikes: oscillation storm");
    }
    {
      // Idle desktop with a page switch every 4 s (a ~32-frame burst, then a
      // 1.5 s refinement train at the budget) on a link that carries it: the
      // bursts are neither congestion nor probing evidence, so the rate holds.
      Scenario s; s.name = "refinement-bursts-40mbps"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 40e6; };
      s.content = [](uint64_t) { return Content::pages; };
      const auto r = simulate(s); print(s, r, 0, 40 * second);
      require(r.decreases.empty() && r.increases.empty(), "bursts: refinement bursts changed the rate");
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "bursts: queue overflow");
    }
    {
      // The same bursts on a link slower than the start rate: the refinement
      // train is real congestion there and the rate comes down.
      Scenario s; s.name = "refinement-bursts-12mbps"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 12e6; };
      s.content = [](uint64_t) { return Content::pages; };
      const auto r = simulate(s); print(s, r, 10 * second, 40 * second);
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "slow bursts: queue overflow");
      require(r.targetMax(10 * second, 40 * second) <= int(12e6), "slow bursts: rate stayed above the link");
    }
    {
      // Long idle after motion: neither growth nor decay without evidence.
      Scenario s; s.name = "long-idle"; s.durationUs = 70 * second; s.capacity = [](uint64_t) { return 50e6; };
      s.content = [](uint64_t at) { return at < 10 * second ? Content::motion : Content::idle; };
      const auto r = simulate(s); print(s, r, 12 * second, 70 * second);
      require(r.targetMin(12 * second, 70 * second) == r.targetMax(12 * second, 70 * second), "idle: rate drifted without evidence");
    }
    {
      // A fast LAN, motion for 8 s, then light typing/cursor updates through
      // 150 ms stalls every 4 s (field case: a delay spike while light
      // cut 52 Mbps to the 2.7 Mbps geometry floor, because what a mostly
      // idle desktop delivers is no capacity measure). The rate must survive.
      Scenario s; s.name = "light-stalls-lan"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 200e6; };
      s.content = [](uint64_t at) { return at < 8 * second ? Content::motion : Content::light; };
      s.stallEveryUs = 4 * second; s.stallUs = 150 * ms;
      const auto r = simulate(s); print(s, r, 8 * second, 40 * second);
      require(r.targetMin(9 * second, 40 * second) >= int(0.6 * r.targetAt(8 * second)), "light stalls: the rate collapsed after delay spikes while application-limited");
    }
    {
      // The same, but the host's own socket write stalls for 300 ms every 4 s
      // (a busy VM): the host queue ages while almost nothing is written.
      Scenario s; s.name = "light-host-stalls"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 200e6; };
      s.hostLeg = [](uint64_t at) { return at >= 8 * second && at % (4 * second) < 300 * ms ? 2e5 : 1e9; };
      s.content = [](uint64_t at) { return at < 8 * second ? Content::motion : Content::light; };
      const auto r = simulate(s); print(s, r, 8 * second, 40 * second);
      require(r.hostOverflow == 0, "light host stalls: host queue overflow");
      require(r.targetMin(9 * second, 40 * second) >= int(0.6 * r.targetAt(8 * second)), "light host stalls: a stalled write collapsed the rate while application-limited");
    }
    {
      // Field case (2026-11-17, a phone laid down with the stream open): the app
      // stopped reporting while the idle desktop still sent its 1 s refresh, the
      // silence rule took 15 % a second down to the geometry floor (2.4 of
      // 17.5 Mbps), and an idle desktop never probes: the first picture after
      // the pause came at the floor. A cut made while application-limited
      // changes nothing that is sent and measures no capacity, so the rate from
      // before it is back as soon as reports show a clear path again.
      Scenario s; s.name = "idle-feedback-pause"; s.durationUs = 60 * second; s.capacity = [](uint64_t) { return 50e6; };
      s.content = [](uint64_t at) { return at < 10 * second || at >= 45 * second ? Content::motion : Content::idle; };
      s.feedbackStopsAtUs = 15 * second; s.feedbackResumesAtUs = 38 * second;
      const auto r = simulate(s); print(s, r, 15 * second, 45 * second);
      const int before = r.targetAt(14 * second);
      require(r.targetAt(37 * second) <= int(0.5 * before), "idle pause: the silence no longer lowers the rate (the scenario lost its point)");
      require(r.targetAt(42 * second) >= int(0.95 * before), "idle pause: the rate from before the silence was not back once reports showed a clear path");
      require(r.targetMax(15 * second, 45 * second) <= before, "idle pause: an idle desktop went above the rate it had evidence for");
    }
    {
      // The same idle desktop through a path that stalls again and again: the
      // cuts made there are undone when the queue drains (they measured nothing).
      Scenario s; s.name = "idle-delay-episode"; s.durationUs = 120 * second;
      s.capacity = [](uint64_t at) { return at >= 20 * second && at < 50 * second && at % (500 * ms) < 100 * ms ? 3e5 : 50e6; };
      s.content = [](uint64_t at) { return at < 10 * second || at >= 100 * second ? Content::motion : Content::idle; };
      const auto r = simulate(s); print(s, r, 20 * second, 50 * second); print(s, r, 50 * second, 100 * second);
      const int before = r.targetAt(19 * second);
      require(r.relayOverflow == 0 && r.hostOverflow == 0, "idle episode: the stalls overflowed a queue (cuts with evidence are another case)");
      require(r.targetMin(20 * second, 50 * second) < int(0.8 * before), "idle episode: the simulated stalls no longer cut the rate (the scenario lost its point)");
      require(r.targetAt(60 * second) >= int(0.95 * before), "idle episode: the rate from before application-limited cuts did not come back on a clear path");
      require(r.targetMax(50 * second, 100 * second) <= before, "idle episode: an idle desktop went above the rate it had evidence for");
    }
    {
      // The same light updates on a link slower than they need: a real
      // bottleneck below the application-limited rate still brings it down.
      Scenario s; s.name = "light-link-3200k"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 3.2e6; };
      s.content = [](uint64_t) { return Content::light; }; s.width = 1280; s.height = 720; s.fps = 30;
      const auto r = simulate(s); print(s, r, 20 * second, 40 * second);
      require(r.hostOverflow == 0 && r.relayOverflow == 0, "light slow link: queue overflow");
      require(r.delayPercentile(20 * second, 40 * second, .95) <= 400, "light slow link: delay not bounded");
    }
    {
      // Feedback stops (client stalled or uplink lost) while video is sent.
      Scenario s; s.name = "feedback-stops"; s.durationUs = 30 * second; s.feedbackStopsAtUs = 15 * second;
      const auto r = simulate(s); print(s, r, 15 * second, 30 * second);
      require(r.targetAt(25 * second) <= int(0.7 * r.targetAt(15 * second)), "stale: no reduction without feedback");
    }
    {
      // 720p30 (geometry floor 2 Mbps): the encoder cannot go below 6 Mbps
      // (content at its quantiser limit) on a 4 Mbps link. No rate fixes that
      // path (the queue grows regardless); cutting further is futile, so the
      // target must follow the real output instead of spiralling to the floor.
      Scenario s; s.name = "encoder-floor-6mbps-link-4"; s.durationUs = 40 * second; s.width = 1280; s.height = 720; s.fps = 30;
      s.capacity = [](uint64_t) { return 4e6; }; s.encoderFloor = 6000000;
      const auto r = simulate(s); print(s, r, 10 * second, 40 * second);
      require(r.targetMin(10 * second, 40 * second) >= 3500000, "encoder floor: target spiralled while the encoder could not follow");
    }
    {
      // The host uplink becomes the bottleneck (VM -> relay 1 Gbps, then 40 Mbps
      // at 10 s, while at the 100 Mbps ceiling): the delay builds in the host
      // send queue itself.
      Scenario s; s.name = "host-leg-drop-40mbps"; s.durationUs = 40 * second; s.capacity = [](uint64_t) { return 1e9; };
      s.hostLeg = [](uint64_t at) { return at < 10 * second ? 1e9 : 40e6; };
      const auto r = simulate(s); print(s, r, 10 * second, 40 * second);
      require(r.hostOverflow == 0, "host leg: host queue overflow");
      require(r.targetMean(13 * second, 40 * second) <= 40e6 && r.targetMean(13 * second, 40 * second) >= 0.6 * (40e6 - audio), "host leg: not near the host uplink");
      require(r.delayPercentile(13 * second, 40 * second, .95) <= 150, "host leg: delay not bounded");
    }
    {
      // 4K60: the geometry floor (MFT degenerate state) is never crossed.
      Scenario s; s.name = "4k-floor-link-10mbps"; s.width = 3840; s.height = 2160; s.durationUs = 30 * second; s.capacity = [](uint64_t) { return 10e6; };
      const auto r = simulate(s); print(s, r, 0, 30 * second);
      require(r.targetMin(0, 30 * second) >= host::adaptiveBitrateFloor(3840, 2160, 60), "4K: target below the encoder floor");
    }
    require(host::adaptiveBitrateFloor(3840, 2160, 60) >= 19000000 && host::adaptiveBitrateFloor(1920, 1080, 60) <= 5000000 && host::adaptiveBitrateFloor(1280, 720, 30) == host::adaptiveMinimumBitrate, "Floor table");
    {
      // UDP media: FEEDBACK every 100 ms on a sending stream, no queue or relay report.
      struct Udp {
        host::BitrateController controller{40000000, 100000000}; uint64_t now = 1000000, pts = 0; int cuts = 0, raises = 0;
        Udp() { controller.geometry(1920, 1080, 60); controller.pathChanged(); }
        void run(int intervals, uint64_t rttUs, uint64_t received, uint64_t lost) {
          for (int n = 0; n < intervals; ++n) {
            for (int frame = 0; frame < 6; ++frame) { now += 16667; controller.sent(now, true, 1, pts += 16667, size_t(double(controller.target()) / 8 / 60)); }
            const int before = controller.target();
            if (const auto value = controller.udpFeedback(now, rttUs, received, lost)) { if (*value < before) ++cuts; else ++raises; }
          }
        }
      };
      { Udp u; u.run(100, 20000, 400, 0); require(u.cuts == 0 && u.controller.target() > 40000000, "UDP: a flat round trip was not room to probe"); }
      { Udp u; u.run(30, 20000, 400, 0); u.cuts = 0; const int before = u.controller.target(); for (uint64_t rtt = 30000; rtt < 300000; rtt += 30000) u.run(1, rtt, 400, 0); require(u.cuts >= 1 && u.controller.target() < before, "UDP: a growing round trip was not congestion"); }
      { Udp u; u.run(30, 20000, 400, 0); u.cuts = 0; const int before = u.controller.target(); u.run(5, 200000, 400, 0); u.run(20, 20000, 400, 0); require(u.controller.target() >= before * 0.8, "UDP: one step of round trip cut like congestion"); }
      { Udp u; u.run(30, 0, 400, 0); const int before = u.controller.target(); u.run(20, 0, 300, 50); require(u.cuts >= 1 && u.controller.target() <= before * 0.86, "UDP: 14 % given up did not lower the bitrate"); }
      // 5 % given up that no cut changes: one proportional cut, (1 - 5 %) x 0.95, then the rate holds (no ratchet, no probing).
      { Udp u; u.run(30, 20000, 400, 0); const int before = u.controller.target(); u.cuts = 0; u.run(40, 20000, 400, 20);
        require(u.cuts == 1 && u.controller.target() >= before * 0.89 && u.controller.target() <= before * 0.92, "UDP: 5 % given up was not one proportional cut"); }
      // Earlier: the first report with loss in a 300 ms window acts, not a 500 ms window's end.
      // The first report cuts at most 15 % (it may be a blackout); the second cuts what both
      // say from the rate that lost it: (1 - 20 %) x 0.95.
      { Udp u; u.run(30, 0, 400, 0); u.cuts = 0; const int before = u.controller.target();
        u.run(1, 0, 320, 80); require(u.cuts == 1 && u.controller.target() >= before * 0.84 && u.controller.target() <= before * 0.86, "UDP: 20 % given up waited for a 500 ms window, or one report cut deep");
        u.run(1, 0, 320, 80); require(u.controller.target() >= before * 0.75 && u.controller.target() <= before * 0.77, "UDP: two reports of 20 % were not cut in proportion"); }
      // 1 % given up in every report: one small cut, then the rate holds without probing into the loss.
      { Udp u; u.run(30, 20000, 400, 0); const int before = u.controller.target(); u.cuts = 0; u.run(50, 20000, 396, 4);
        require(u.cuts == 1 && u.controller.target() >= before * 0.93 && u.controller.target() <= before * 0.95, "UDP: 1 % given up was not one small cut, or probed into the loss"); }
      // A full pacer queue halves the rate of a path that shows a queue or a loss, or was not heard for a while.
      { Udp u; u.run(30, 20000, 400, 0); u.run(1, 60000, 400, 0); const int before = u.controller.target(); const auto first = u.controller.udpBacklog(u.now); require(first && *first <= before / 2 && !u.controller.backlogs(), "UDP: a pacer backlog on a queueing path did not halve"); require(!u.controller.udpBacklog(u.now + 1000), "UDP: a second backlog cut within 150 ms"); }
      { Udp u; u.run(30, 0, 400, 0); const int before = u.controller.target(); const auto late = u.controller.udpBacklog(u.now + second); require(late && *late <= before / 2, "UDP: a pacer backlog on a path that went quiet did not halve"); }
      // office-rate-v1: with room on the path it cuts nothing. A Host before 1.1.82 halved here too.
      { Udp u; u.run(30, 0, 400, 0); const int before = u.controller.target(); require(!u.controller.udpBacklog(u.now) && u.controller.target() == before && u.controller.backlogs() == 1, "UDP: a pacer backlog cut the rate of a path with room");
        u.controller.officeRate(false); const auto cut = u.controller.udpBacklog(u.now); require(cut && *cut <= before / 2, "UDP: without the rule a pacer backlog did not halve"); }
      // Round trips and arrival clocks are different numbers: neither floor survives a change of path.
      { Udp u; u.run(30, 200000, 400, 0); u.controller.pathChanged(); const int before = u.controller.target(); u.run(10, 2000, 400, 0); u.cuts = 0; u.run(10, 8000, 400, 0); require(u.cuts == 0 && u.controller.target() >= before, "UDP: a new path inherited the old floor"); }
      { // First reports on a 12 Mbps link with the 20 Mbps starting target.
        // The half-second usage window is not full yet. The delay cut is
        // tentative, but confirmed loss must supersede its pending undo.
        BitrateController c(20000000, 100000000); c.geometry(1920, 1080, 60); c.pathChanged();
        uint64_t at = 1000;
        const auto report = [&](uint64_t rtt, uint64_t received, uint64_t lost, uint64_t arrived, uint64_t sent) {
          for (uint64_t f = 0; f < 6; ++f) {
            const auto t = at + f * 16667;
            c.sent(t, true, 1, t, size_t(c.target() / 480));
          }
          at += 100000;
          c.udpFeedback(at + 4000, rtt, received, lost, arrived, sent);
        };
        report(8250, 1, 0, 0, 0);
        report(43750, 102, 0, 118000, 275000);
        report(43250, 132, 1, 153000, 343000);
        require(c.target() == 17000000, "Startup fixture did not make a tentative delay cut");
        report(43750, 132, 10, 152000, 298000);
        const int cut = c.target();
        require(cut <= 12000000, "Startup loss did not lower the rate to the link's capacity");
        report(28000, 135, 29, 147000, 117000);
        require(c.target() <= cut, "A draining queue undid a newer loss cut");
      }
      { // The first report after the switch has no interval. Only a second
        // severe shortfall with actual loss confirms the initial overload.
        const auto opening = [](uint64_t firstBytes, uint64_t nextBytes, uint64_t loss, uint64_t delay, bool changePath,
                                uint64_t received = 132, uint64_t rttUs = 43250) {
          BitrateController c(20000000, 100000000); c.pathChanged();
          c.udpFeedback(205000, 43750, 102, 0, firstBytes, 275000);
          require(c.target() == 20000000, "The first report alone changed the rate");
          if (changePath) c.pathChanged();
          c.udpFeedback(205000 + delay, rttUs, received, loss, nextBytes, 343000);
          return c.target();
        };
        require(opening(118000, 153000, 0, 100000, false) == 20000000, "Startup cut without loss");
        require(opening(118000, 153000, 1, 100000, true) == 20000000, "A path inherited a startup shortfall");
        require(opening(118000, 153000, 1, 500000, false) == 20000000, "A stale startup report counted");
        require(opening(118000, 153000, 1, 100000, false, 132, 0) == 20000000, "Startup used a missing RTT");
        // With fewer than 30 datagrams in the second report the normal
        // loss window still applies, but it cannot justify a deep cut.
        require(opening(118000, 153000, 1, 100000, false, 28) >= 17000000, "Startup used too few datagrams");
        require(opening(10000, 153000, 1, 100000, false) == 20000000, "Startup used a blackout to estimate capacity");
        require(opening(118000, 343000, 1, 100000, false) == 20000000, "A full second report confirmed an overload");
        const int cut = opening(118000, 153000, 1, 100000, false);
        require(cut > 8000000 && cut < 9000000, "Startup ignored two severe shortfalls with confirmed loss");
      }
      { // A 20 Mbps starting setting is not evidence that a new path
        // carried 20 Mbps. Only the second report spans a known interval.
        const auto openingRecovery = [](bool changePath, int fps) {
          BitrateController c(20000000, 100000000, fps);
          c.geometry(1920, 1080, fps, 30);  // Same lower bound at both refresh rates.
          c.pathChanged();
          c.udpFeedback(205000, 43750, 102, 0, 118000, 275000);
          c.udpFeedback(305000, 43250, 132, 1, 153000, 343000);
          const int low = c.target();
          require(low > 8000000 && low < 9000000, "Ordinary initial loss cut changed");
          uint64_t now = 305000;
          const auto advance = [&](uint64_t rtt) {
            const auto bytes = size_t(c.target() / 80);
            for (int n = 0; n < 6; ++n) c.sent(now + n * 16666, true, 1, now + n * 16666, bytes / 6);
            now += 100000;
            c.udpFeedback(now, rtt, 115, 0, bytes, bytes);
          };
          // Keep the pipe busy. Let the queue drain, then leave 3.5 ms
          // standing while the encoder nears the observed 12.24 Mbps.
          for (int n = 0; n < 35 && c.target() < 10500000; ++n) advance(12000);
          require(c.target() >= 10500000, "Startup protection kept a clear path at the cut rate");
          // Small variations should not prevent recovery to 90% of the
          // measured delivery rate. At that point the same queue matters.
          for (int n = 0; n < 15 && c.target() < 11016000; ++n) advance(15500);
          const int reached = c.target();
          require(reached >= 11016000, "Opening queue margin blocked recovery below the measured rate");
          if (changePath) { c.pathChanged(); advance(12000); }
          for (int n = 0; n < 15; ++n) advance(15500);
          const int queued = c.target();
          for (int n = 0; n < 110; ++n) advance(12000);
          require(c.target() > 20000000, "Measured opening rate became a permanent cap");
          return queued - reached;
        };
        require(openingRecovery(false, 60) == 0, "Probed back into a queue at an unproven starting rate");
        require(openingRecovery(true, 60) > 0, "A path inherited the previous opening's queue margin");
        require(openingRecovery(false, 120) > 0, "Opening margin changed the high-refresh probe threshold");
      }
      std::cout << "{\"kind\":\"bitrate-controller-udp\",\"passed\":12}\n";
      // What arrived (arrivedBytes against sentBytes), the remembered limit and the way back after a deep cut.
      // One report: 100 ms of video at the target, `share` of its bytes arrived, `lost` datagrams given up.
      struct Told {
        host::BitrateController controller{50000000, 100000000}; uint64_t now = 1000000, pts = 0;
        Told() { controller.geometry(1920, 1080, 60); controller.pathChanged(); run(20, 1, 0); }
        void run(int reports, double share, uint64_t lost, uint64_t rttUs = 20000) {
          for (int n = 0; n < reports; ++n) {
            for (int frame = 0; frame < 6; ++frame) { now += 16667; controller.sent(now, true, 1, pts += 16667, size_t(double(controller.target()) / 8 / 60)); }
            const uint64_t sent = uint64_t(double(controller.target()) / 80), datagrams = sent / 1200;
            (void)controller.udpFeedback(now, rttUs, datagrams - std::min(lost, datagrams), lost, uint64_t(double(sent) * share), sent);
          }
        }
        // No report for `gapUs` while the stream goes on at `load` of its target. Then the report that ends the hole:
        // it counts everything sent over it, `share` of that as arrived, with that round trip; `held` more come with
        // it and tell nothing (the client wrote them while its adapter was away).
        void hole(uint64_t gapUs, double share, uint64_t rttUs, int held, double load = 1) {
          uint64_t sent = 0;
          for (const uint64_t end = now + gapUs; now < end;) { now += 16667; const auto frame = size_t(double(controller.target()) * load / 8 / 60); controller.sent(now, true, 1, pts += 16667, frame); sent += frame; }
          const auto arrived = uint64_t(double(sent) * share);
          (void)controller.udpFeedback(now, rttUs, arrived / 1200, 0, arrived, sent);
          for (int n = 0; n < held; ++n) (void)controller.udpFeedback(now, 0, 0, 0, 0, 0);
        }
      };
      {  // Late loss reports while everything sent arrives: the episode is over, 5 %, not the share reported lost.
        Told t; const int before = t.controller.target(); t.run(1, 1, 150); t.run(1, 1, 150);
        require(t.controller.target() >= int(0.8 * before) && t.controller.target() < before, "Arrival: reports of an episode already over cut deep");
      }
      { // After a fivefold drop in capacity, the first cut stops at 30%.
        // More than a feedback window later the same loss share with a
        // standing queue and too little delivery is still congestion.
        for (const bool queued : {false, true}) {
          Told t;
          const int before = t.controller.target();
          const auto loss = [](int rate) { return uint64_t(rate / 80 / 1200 / 5); };
          const uint64_t rtt = queued ? 45000 : 20000;
          t.run(1, 0.2, 0, rtt); t.run(1, 0.2, loss(before), rtt);
          const int first = t.controller.target();
          require(first >= before * 0.29 && first <= before * 0.31, "First cut was not bounded");
          t.run(4, 0.6, loss(first), rtt);
          if (queued) require(t.controller.target() < first * 0.7, "A full queue with short delivery was mistaken for fixed radio loss");
          else require(t.controller.target() == first, "Fixed loss without a queue caused a second cut");
        }
      }
      {  // Two reports in a row with 40 % arrived: the path carries that, decided on the second report, with or without a second lossy one.
        Told t; const int before = t.controller.target(); t.run(1, 0.4, 0); t.run(1, 0.4, 60);
        require(t.controller.target() <= int(0.42 * before) && t.controller.target() >= int(0.33 * before), "Arrival: a path that carries 40 % was not cut to it at the first report of loss");
      }
      {  // One short report between two whole ones is a blip: at most the 15 % of one report with loss.
        Told t; const int before = t.controller.target(); t.run(1, 1, 0); t.run(1, 0.3, 40);
        require(t.controller.target() >= int(0.84 * before), "Arrival: one short report cut like a path that carries less");
      }
      {  // Almost nothing arrives: an outage is no capacity. At most 15 %, once, however long it lasts.
        Told t; const int before = t.controller.target(); t.run(8, 0.02, 200);
        require(t.controller.target() >= int(0.84 * before), "Arrival: an outage was cut like a capacity");
      }
      {  // The way back: a deep cut, then a clear path. Half the old rate at once, 90 % of it within three seconds.
        Told t; const int before = t.controller.target(); t.run(1, 0.2, 0); t.run(1, 0.2, 100); const int cut = t.controller.target();
        require(cut <= int(0.35 * before), "Way back: fixture, the deep cut");
        t.run(13, 1, 0); require(t.controller.target() >= int(0.5 * before), "Way back: a clear second after a deep cut did not bring half the rate back");
        t.run(20, 1, 0); require(t.controller.target() >= int(0.88 * before), "Way back: the rate from before a dip was not back within three seconds");
      }
      {  // The change lasts: the try is cut, and no second try follows it for ten seconds (plain probing only).
        Told t; const int before = t.controller.target(); t.run(1, 0.2, 0); t.run(1, 0.2, 100); t.run(13, 1, 0);
        require(t.controller.target() >= int(0.5 * before), "Way back: fixture, the try");
        t.run(1, 0.4, 0); t.run(1, 0.4, 100); const int again = t.controller.target(); t.run(11, 1, 0);
        require(again <= int(0.3 * before) && t.controller.target() <= int(1.25 * again), "Way back: a failed try was tried again at once");
      }
      {  // The later cuts of one episode start from a rate already cut. The rate is not held at what they left
         // (field 2026-11-23: minutes at the floor of a path that carried 58 Mbps).
        Told t; const int before = t.controller.target(); t.run(1, 0.6, 0); t.run(1, 0.6, 80); t.run(4, 1, 0); t.run(1, 1, 40); t.run(1, 1, 40);
        const int low = t.controller.target(); require(low < int(0.62 * before), "Limit: fixture, the cuts");
        t.run(60, 1, 0); require(t.controller.target() >= int(0.9 * before), "Limit: the rate stayed where the later cuts of one episode left it");
      }
      {  // path-pause-v1: a pause of the path (a deep short report, then a whole one with the round trip back at its
         // floor). What it dropped, reported as given up after it, is not cut for, not remembered, and counted.
        Told t; const int before = t.controller.target(); t.run(1, 0.3, 0, 80000); t.run(1, 1, 0); t.run(1, 1, 60); t.run(1, 1, 30);
        require(t.controller.target() >= before && t.controller.pauses() == 1 && t.controller.pauseLost() == 90, "Pause: the loss a pause dropped was cut for");
        // Every 2.1 s for a minute (field 2026-11-26/27): still the rate it had.
        for (int n = 0; n < 28; ++n) { t.run(1, 0.3, 0, 80000); t.run(1, 1, 0); t.run(1, 1, 60); t.run(18, 1, 0); }
        require(t.controller.target() >= int(0.98 * before) && t.controller.pauses() == 29, "Pause: periodic pauses lowered the rate");
      }
      {  // The same loss while the round trip stays up (a queue that stands): congestion, cut as before.
        Told t; const int before = t.controller.target(); t.run(1, 0.3, 0, 80000); t.run(1, 1, 0, 60000); t.run(1, 1, 60, 60000);
        require(t.controller.target() < before && t.controller.pauses() == 0 && t.controller.pauseLost() == 0, "Pause: loss behind a standing queue was taken for a pause");
      }
      {  // A shallow short report (70 % arrived: a probe that overflowed a shallow queue drops only the excess): no pause.
        Told t; t.run(1, 0.7, 0); t.run(1, 1, 0); t.run(1, 1, 60);
        require(t.controller.pauses() == 0 && t.controller.pauseLost() == 0, "Pause: a shallow overflow was taken for a pause");
      }
      {  // path-pause-v2: a pause longer than a report interval (a wireless adapter that scans: field 2026-12-07, two
         // of 0.5 s three seconds apart). The report that ends it is late by the pause and shows almost nothing of half
         // a second's sending as arrived, four more come with it, and what the pause dropped is reported 0.3 s later.
         // A stream that uses its target keeps its rate; the loss is the pause's, counted once per pause.
        Told t; const int before = t.controller.target();
        t.hole(500000, 0.03, 480000, 4); require(t.controller.target() >= before, "Scan: the first report after a pause was cut for");
        t.run(2, 1, 0); t.run(1, 1, 75); t.run(1, 1, 0);
        require(t.controller.target() >= before && t.controller.pauses() == 1 && t.controller.pauseLost() == 75, "Scan: the loss a long pause dropped was cut for");
        t.run(22, 1, 0); t.hole(500000, 0.03, 480000, 4); t.run(2, 1, 0); t.run(1, 1, 49); t.run(10, 1, 0);
        require(t.controller.target() >= before && t.controller.pauses() == 2 && t.controller.pauseLost() == 124, "Scan: the second pause of a pair lowered the rate");
      }
      {  // The report behind the burst may still be short, with loss (the access point dropped part of what it held):
         // that is the pause's too, and the report that ended the hole is not the first of two short ones. A second
         // short report is a path that carries less.
        Told t; t.hole(500000, 0.03, 480000, 4); const int before = t.controller.target(); t.run(1, 0.5, 60);
        require(t.controller.target() >= before && t.controller.pauseLost() == 60, "Scan: the short report behind a pause was cut for");
        t.run(1, 0.5, 60); require(t.controller.target() <= int(0.55 * before), "Scan: a path that carries half after a pause was not cut to it");
      }
      {  // The same pause, but the queue behind it stands (the round trip stays up, not shrinking): still cut, by the
         // two-reports rule, on the first report after the burst.
        Told t; const int before = t.controller.target(); t.hole(500000, 0.03, 480000, 4); t.run(2, 1, 0, 470000);
        require(t.controller.target() < int(0.9 * before), "Scan: a queue that stands behind a pause was not cut");
      }
      {  // Reports lost on a path that works leave the same hole in time, but the next one shows what arrived, on
         // time: no pause. A path that then carries 70 % is cut to it at the second short report, loss and all.
        Told t; t.hole(300000, 0.7, 20000, 0); const int before = t.controller.target(); t.run(1, 0.7, 100);
        require(t.controller.pauses() == 0 && t.controller.pauseLost() == 0 && t.controller.target() <= int(0.7 * before), "Scan: lost reports on a path that carries less were taken for a pause");
      }
      {  // A stream that sends too little to say what arrived: the pause shows in the round trip of the report that
         // ends the hole. The same hole with the round trip at its floor is lost reports.
        Told late; late.hole(500000, 0.03, 480000, 4, 0.005); late.run(2, 1, 0); late.run(1, 1, 5);
        Told lost; lost.hole(500000, 0.03, 20000, 0, 0.005);
        require(late.controller.pauses() == 1 && late.controller.pauseLost() == 5 && lost.controller.pauses() == 0, "Scan: a light stream's pause was not read from its round trip");
      }
      {  // Two short reports are compared across reports that tell nothing, but not across more than 0.4 s: a short one,
         // one empty, a short one with loss is a path that carries less; with five empty ones between, a blip.
        Told near; const int before = near.controller.target(); near.run(1, 0.5, 0);
        (void)near.controller.udpFeedback(near.now += 100000, 20000, 10, 0, 1000, 1000); near.run(1, 0.5, 60);
        Told far; far.run(1, 0.5, 0);
        for (int n = 0; n < 5; ++n) (void)far.controller.udpFeedback(far.now += 100000, 20000, 10, 0, 1000, 1000);
        far.run(1, 0.5, 60);
        require(near.controller.target() <= int(0.55 * before) && far.controller.target() >= int(0.84 * before), "Arrival: short reports were not compared across an empty one, or were across half a second");
      }
      std::cout << "{\"kind\":\"bitrate-controller-arrival\",\"passed\":17}\n";
      // path-edge-v1: the queue a raise of the rate is filling. One report: 100 ms of video at `load` of the target,
      // `share` of it arrived, with that round trip (its floor is 20 ms). The rate is being raised when a case begins.
      struct Edge {
        host::BitrateController controller{20000000, 100000000}; uint64_t now = 1000000, pts = 0;
        Edge() { controller.geometry(1920, 1080, 60); controller.pathChanged(); run(20, 20000); }
        void run(int reports, uint64_t rttUs, double load = 1, double share = 1) {
          for (int n = 0; n < reports; ++n) {
            for (int frame = 0; frame < 6; ++frame) { now += 16667; controller.sent(now, true, 1, pts += 16667, size_t(double(controller.target()) * load / 8 / 60)); }
            const uint64_t sent = uint64_t(double(controller.target()) * load / 80);
            (void)controller.udpFeedback(now, rttUs, sent / 1200, 0, uint64_t(double(sent) * share), sent);
          }
        }
      };
      { // At 60 fps, a 5 ms queue is a reason to hold, not to cut.
        Edge e; const int before = e.controller.target();
        e.run(3, 25000);
        require(e.controller.target() == before && !e.controller.edges(), "A busy path was probed at full frame rate");
        e.run(2, 24000);
        require(e.controller.target() > before, "The rate did not rise again on a clear path");
      }
      { // A reduced frame rate must have room to recover.
        Edge e; const int before = e.controller.target();
        e.controller.paced(45); e.run(2, 25000);
        require(e.controller.target() > before, "Holding probes kept a reduced frame rate down");
      }
      { // A new high-refresh geometry keeps the existing probe threshold.
        Edge e; const int before = e.controller.target();
        e.controller.geometry(1920, 1080, 120); e.run(2, 25000);
        require(e.controller.target() > before, "A high-refresh path inherited the 60 fps threshold");
      }
      {  // A queue of 11 ms, then 14: one step back of 6 % at the second report, long before the 30 ms of a delay cut.
        Edge e; const int before = e.controller.target(); require(before >= 30000000 && before <= 40000000, "Edge: fixture, the rate that was being raised");
        e.run(1, 31000); require(e.controller.edges() == 0 && e.controller.target() == before, "Edge: one report of a standing queue moved the rate");
        e.run(1, 34000); const int stepped = e.controller.target();
        require(e.controller.edges() == 1 && stepped >= int(0.93 * before) && stepped <= int(0.96 * before), "Edge: a queue that grew behind a raise was not stepped back from by 6 %");
        // One step for one raise: the queue grows for a moment yet, and no second step follows.
        e.run(1, 37000); e.run(1, 40000); require(e.controller.edges() == 1 && e.controller.target() == stepped, "Edge: a second step back followed the same raise");
        // The way back is the gentle one: a second and a half of a clear path brings about the rate it left, not a quarter more.
        e.run(15, 20000); const int back = e.controller.target();
        require(back > stepped && back <= int(1.03 * before), "Edge: the way back to the edge was not gentle");
        // Past the rate it left by 5 % with no queue: no edge there, plain probing again.
        e.run(30, 20000); require(e.controller.target() >= int(1.5 * before) && e.controller.edges() == 1, "Edge: a rate passed without a queue kept the climb gentle");
      }
      {  // A queue that stands and does not grow is held as before (no probing into it, no step).
        Edge e; const int before = e.controller.target(); e.run(1, 31000); e.run(3, 31500);
        require(e.controller.edges() == 0 && e.controller.target() == before, "Edge: a queue that did not grow was stepped back from");
      }
      {  // A queue that wobbles is not one that grows: after it shrank by a tenth the measure starts again (11, 12,
         // 10.2, 12.5, 13.2 ms: 2.2 ms above its first report, 0.7 above the first since it shrank).
        Edge e; const int before = e.controller.target(); e.run(1, 31000); e.run(1, 32000); e.run(1, 30200); e.run(1, 32500); e.run(1, 33200);
        require(e.controller.edges() == 0 && e.controller.target() == before, "Edge: a queue that wobbles was taken for one that grows");
      }
      {  // A queue that grows more than a second after the last raise is not that raise's.
        Edge e; const int before = e.controller.target(); e.run(12, 32000); e.run(1, 36000);
        require(e.controller.edges() == 0 && e.controller.target() == before, "Edge: a queue long after the last raise was taken for the raise's");
      }
      {  // Paced at 30 pictures a second a frame's own time through a narrow link reads as up to 20 ms: 11 and 14 ms
         // are no queue there, 21 and 24 are.
        Edge e; e.controller.paced(30); e.run(1, 31000); e.run(1, 34000);
        require(e.controller.edges() == 0, "Edge: a frame's own time at 30 pictures a second was taken for a queue");
        e.run(1, 41000); e.run(1, 44000); require(e.controller.edges() == 1, "Edge: a queue above a frame's own time was not stepped back from at 30 pictures a second");
      }
      {  // A stream that uses half its target fills nothing by a raise.
        Edge e; const int before = e.controller.target(); e.run(5, 20000, 0.5); const int raised = e.controller.target(); e.run(1, 31000, 0.5); e.run(1, 34000, 0.5);
        require(raised > before && e.controller.edges() == 0 && e.controller.target() == raised, "Edge: a stream that does not use its target was stepped back");
      }
      {  // Right after a pause of the path (a deep short report, then a whole one) the round trip is the pause's own.
        Edge e; e.run(1, 20000, 1, 0.3); e.run(1, 31000); e.run(1, 34000);
        require(e.controller.pauses() == 1 && e.controller.edges() == 0, "Edge: the delay a pause left was taken for a raise's queue");
      }
      // path-floor-v1: a delay that stands 80 ms above the floor. The stream uses its target, so every cut changes what is
      // sent, and the delay stays: no queue of ours. It is the path's own after one and a half to two and a half seconds.
      struct Longer : Edge {
        // Reports of 100 ms with exactly these bytes sent in each; `lost` datagrams.
        void fixed(int reports, uint64_t rttUs, uint64_t bytes, uint64_t lost = 0) {
          for (int n = 0; n < reports; ++n) { for (int frame = 0; frame < 6; ++frame) { now += 16667; controller.sent(now, true, 1, pts += 16667, size_t(bytes / 6)); } (void)controller.udpFeedback(now, rttUs, bytes / 1200, lost, bytes, bytes); }
        }
      };
      {
        Longer e; const int before = e.controller.target(); e.run(12, 100000); const int low = e.controller.target();
        require(low <= int(0.8 * before) && e.controller.floors() == 0, "Floor: fixture, a delay that has just begun to stand is cut for");
        e.run(13, 100000); require(e.controller.floors() == 1 && std::abs(e.controller.floorRoseMs() - 80) < 1 && e.controller.standingDelayMs(e.now) < 1, "Floor: a delay no cut changed was not taken for the path's own");
        e.run(25, 100000); require(e.controller.floors() == 1 && e.controller.target() >= int(0.85 * before), "Floor: the cuts made for the path's own delay were not given back");
        // The path is short again: the floor falls at once, nothing is cut, and 80 ms later is a queue as before.
        const int far = e.controller.target(); e.run(10, 20000); require(e.controller.target() >= far, "Floor: a path that became shorter was cut for");
        e.run(6, 100000); require(e.controller.target() < far, "Floor: the longer path was remembered after it had become short again");
      }
      {  // The same bytes in every report: the link may take out just that. Nothing is shown, so nothing is learned.
        Longer e; const uint64_t bytes = uint64_t(e.controller.target()) / 80; e.fixed(50, 100000, bytes); require(e.controller.floors() == 0, "Floor: a queue that may be ours was taken for the path's own");
        e.fixed(5, 100000, bytes / 4); e.fixed(12, 100000, bytes / 4); require(e.controller.floors() == 1, "Floor: less was sent and the delay stayed, and it was not seen");
      }
      {  // A queue that shrinks while less is sent is ours, however slowly; so is one that grows; and one that drops.
        Longer shrinks; for (int n = 0; n < 40; ++n) shrinks.run(1, uint64_t(200000 - 3000 * n)); require(shrinks.controller.floors() == 0, "Floor: a queue that drained was taken for the path's own");
        Longer grows; for (int n = 0; n < 40; ++n) grows.run(1, uint64_t(60000 + 4000 * n)); require(grows.controller.floors() == 0, "Floor: a queue that grew was taken for the path's own");
        Longer drops; const uint64_t bytes = uint64_t(drops.controller.target()) / 80; for (int n = 0; n < 10; ++n) { drops.fixed(4, 100000, bytes / (1 + n % 2)); drops.fixed(1, 100000, bytes, 3); } require(drops.controller.floors() == 0, "Floor: a full queue that drops was taken for the path's own");
      }
      {  // A full link carries the same whatever is sent: a delay that stands while the half seconds hold five reports or seven is ours.
        Longer e; const uint64_t bytes = uint64_t(e.controller.target()) / 80;
        const auto quick = [&](int reports, uint64_t spacing) { for (int n = 0; n < reports; ++n) { for (int frame = 0; frame < 6; ++frame) { e.now += spacing / 6; e.controller.sent(e.now, true, 1, e.pts += 16667, size_t(bytes / 6)); } (void)e.controller.udpFeedback(e.now, 400000, bytes / 1200, 0, bytes * spacing / 100000, bytes * spacing / 100000); } };
        for (int n = 0; n < 8; ++n) { quick(5, 100200); quick(7, 84000); } require(e.controller.floors() == 0, "Floor: half seconds that hold more reports were taken for a higher rate");
        // Two reports lost: the next one tells of three times as long and three times as much.
        for (int n = 0; n < 10; ++n) { quick(3, 100200); quick(1, 300000); } require(e.controller.floors() == 0, "Floor: a report that stands for three was taken for a higher rate");
      }
      {  // A deep queue that moves by more than 40 ms from one half second to the next is no standing delay.
        Longer e; const uint64_t bytes = uint64_t(e.controller.target()) / 80; for (int n = 0; n < 40; ++n) e.fixed(1, 1000000 + (n / 5 % 2 ? 90000 : 0), n / 5 % 2 ? bytes : bytes / 2); require(e.controller.floors() == 0, "Floor: a deep queue that moved was taken for a standing delay");
      }
      {  // An idle desktop: hardly anything is sent, a little more in some reports. The target is back whole.
        Longer e; const int before = e.controller.target(); for (int n = 0; n < 45; ++n) e.fixed(1, 120000, n % 7 ? 1200 : 9000);
        require(e.controller.floors() == 1 && e.controller.target() >= before, "Floor: an idle desktop's rate stayed down on a path that became longer");
      }
      {  // Without the rule (a Host before 1.1.88).
        Longer e; e.controller.pathFloor(false); const int before = e.controller.target(); e.run(50, 100000); require(e.controller.floors() == 0 && e.controller.target() <= before / 4, "Floor: the rule's switch does not switch it off, or the old fall is gone");
      }
      // path-noise-v1: a round trip that varies by itself.
      {  // Up and down by 14 ms: after four such falls that much is no queue, and the rate goes on.
        Edge e; const int before = e.controller.target(); for (int n = 0; n < 40; ++n) e.run(1, n % 3 == 1 ? 34000 : 20000);
        require(e.controller.noiseMs() >= 13 && e.controller.noiseMs() <= 15 && e.controller.edges() <= 3, "Noise: a round trip that goes up and down was read as a queue again and again");
        require(e.controller.target() > before, "Noise: the rate did not go on on a path whose round trip only varies");
        Edge old; old.controller.pathNoise(false); for (int n = 0; n < 40; ++n) old.run(1, n % 3 == 1 ? 34000 : 20000); require(old.controller.noiseMs() == 0 && old.controller.target() <= e.controller.target(), "Noise: the rule's switch does not switch it off");
      }
      {  // A queue that stands on such a path is still seen: the least of four reports is far over what varies.
        Edge e; for (int n = 0; n < 40; ++n) e.run(1, n % 3 == 1 ? 34000 : 20000); const int before = e.controller.target();
        for (int n = 0; n < 12; ++n) e.run(1, uint64_t(80000 + 3000 * n + (n % 3 == 1 ? 14000 : 0))); require(e.controller.target() <= int(0.9 * before), "Noise: a real queue on a path that varies was not cut for");
      }
      {  // Three pauses in four seconds are three falls, not a path that varies; nor is a queue that drains after a cut.
        Edge e; for (int n = 0; n < 3; ++n) { e.run(1, 60000); e.run(11, 20000); } require(e.controller.noiseMs() == 0, "Noise: three single delays were taken for a path that varies");
        Edge cut; cut.run(1, 80000); cut.run(1, 90000); const int low = cut.controller.target(); for (int n = 0; n < 6; ++n) cut.run(1, uint64_t(90000 - 12000 * n)); require(low < 40000000 && cut.controller.noiseMs() == 0, "Noise: the queue a cut drains was taken for noise");
      }
      {  // Another transport starts from nothing.
        Edge e; for (int n = 0; n < 40; ++n) e.run(1, n % 3 == 1 ? 34000 : 20000); e.controller.pathChanged(); require(e.controller.noiseMs() == 0, "Noise: kept over a change of the path");
      }
      std::cout << "{\"kind\":\"bitrate-controller-floor-noise\",\"passed\":20}\n";
      {  // Without the rule (a Host before 1.1.69): the rate is held where the queue grows.
        Edge e; e.controller.pathEdge(false); const int before = e.controller.target(); e.run(1, 31000); e.run(1, 34000);
        require(e.controller.edges() == 0 && e.controller.target() == before, "Edge: the rule's switch does not switch it off");
      }
      {  // The journal's gate (path_edge_record.hpp): the first step gets a row, then one a minute at most, and that
         // row carries the deepest queue among the steps since, with the rate that one left.
        host::PathEdgeGate gate;
        const auto first = gate.stepped(1000000, 30000000, 14.4);
        require(first && *first == host::PathEdgeGate::Row{30000, 14, 0}, "Edge record: the first step got no row of its own");
        require(!gate.stepped(20000000, 31000000, 22.0) && !gate.stepped(60900000, 29000000, 12.0), "Edge record: more than one row within a minute");
        const auto next = gate.stepped(61000000, 28000000, 13.0);
        require(next && *next == host::PathEdgeGate::Row{31000, 22, 2}, "Edge record: the minute's row does not carry its deepest queue and the steps without a row");
        const auto alone = gate.stepped(200000000, 27000000, 11.0);
        require(alone && *alone == host::PathEdgeGate::Row{27000, 11, 0}, "Edge record: a row kept what the row before it told");
      }
      std::cout << "{\"kind\":\"bitrate-controller-edge\",\"passed\":12}\n";
    }
    {
      // office-rate-v1 (bitrate_controller.hpp, proofShare): a desktop that rests, then sends a page at once. Each report
      // covers 100 ms; `mbps` is what went out in it, `share` what of it arrived.
      struct Office {
        host::BitrateController controller; uint64_t now = 1000000, pts = 0;
        explicit Office(int start, bool rule = true) : controller(start, 100000000) { controller.geometry(1712, 1292, 60, host::pathFrameLowest(60)); controller.pathChanged(); controller.officeRate(rule); rest(20); }
        void report(double mbps, uint64_t rttUs = 25000, uint64_t lost = 0, double share = 1, uint64_t lateUs = 0) {
          now += 100000; const auto sent = uint64_t(mbps * 1e6 / 80), arrived = uint64_t(double(sent) * share);
          controller.sent(now, true, 1, pts += 100000, size_t(sent)); (void)controller.udpFeedback(now, rttUs, arrived / 1200 + 1, lost, arrived, sent, lateUs);
        }
        void rest(int reports, uint64_t rttUs = 25000) { for (int n = 0; n < reports; ++n) report(0.3, rttUs); }
      };
      {  // A page that went out at 24 Mbps from a target of 8 and arrived whole: nine tenths of it, two clear reports later.
        Office o(8000000); require(o.controller.target() == 8000000, "Office: a resting desktop's target moved");
        o.report(24); o.report(24); require(o.controller.target() == 8000000, "Office: a burst raised the target before the reports after it");
        o.rest(2); require(o.controller.target() >= 21000000 && o.controller.target() <= 21700000 && o.controller.proofs() == 1, "Office: a whole burst did not raise the target to what it showed (" + std::to_string(o.controller.target()) + ")");
        o.rest(50); require(o.controller.target() >= 21000000, "Office: the target sank while the desktop rested");
      }
      {  // What proves nothing: a burst that left a queue, one that lost, a short one, and any without the rule.
        Office queue(8000000); queue.report(24); queue.report(24, 40000); queue.rest(6, 40000); require(queue.controller.target() <= 8000000 && !queue.controller.proofs(), "Office: a burst whose queue stands raised the target");
        // When it drains, what arrived over the time it took is what the path carried: 24 Mbps over half of it.
        Office drained(8000000); drained.report(24); drained.report(24, 40000); drained.rest(1, 40000); drained.rest(5); require(drained.controller.target() > 8000000 && drained.controller.target() <= 11000000, "Office: a burst that had to drain proved more than it carried (" + std::to_string(drained.controller.target()) + ")");
        Office loss(8000000); loss.report(24); loss.report(24, 25000, 3); loss.rest(5); require(loss.controller.target() <= 8000000 && !loss.controller.proofs(), "Office: a burst that lost raised the target");
        Office small(8000000); small.report(0.5); small.report(2.5); small.rest(5); require(small.controller.target() == 8000000, "Office: 40 KB did not arrive and still proved a rate");
        Office before(8000000, false); before.report(24); before.report(24); before.rest(20); require(before.controller.target() == 8000000, "Office: the rule's switch does not switch it off");
      }
      {  // The rate that lost is not passed by a burst: ceilingMargin of it, until that memory ends.
        Office o(20000000); o.report(20, 25000, 60, 0.8); o.report(20, 25000, 60, 0.8); const int cut = o.controller.target(); o.rest(8);
        for (int n = 0; n < 3; ++n) { o.report(40); o.report(40); o.rest(10); }
        require(cut < 20000000 && o.controller.target() <= 20000000, "Office: bursts took the target past the rate that lost (" + std::to_string(o.controller.target()) + ")");
      }
      {  // A page of a megabyte was just coded and hardly any of it has arrived when two reports come late: one step, given
         // back when the queue drains. A Host before 1.1.82 cut to the little that had arrived, the floor of the rate.
        const auto twice = [](bool rule) { Office o(20000000, rule); o.controller.sent(o.now + 1000, true, 1, o.pts + 1000, 1000000); o.report(3, 70000); o.report(3, 95000); const int low = o.controller.target(); o.report(3, 25000); o.rest(10); return std::pair{low, o.controller.target()}; };
        const auto [low, back] = twice(true); require(low >= 16000000 && back >= 19000000, "Office: two late reports took a page's rate down (" + std::to_string(low) + ", " + std::to_string(back) + ")");
        const auto [floor, stays] = twice(false); require(floor <= 4000000 && stays <= 4000000, "Office: the model no longer shows the fall of a Host before 1.1.82 (" + std::to_string(floor) + ", " + std::to_string(stays) + ")");
      }
      {  // A report that waited here is no queue on the path: the same two round trips, read that much late.
        Office o(20000000); o.report(3, 70000, 0, 1, 45000); o.report(3, 95000, 0, 1, 70000); require(o.controller.target() == 20000000 && o.controller.standingExcessMs() < 1, "Office: the Host's own lateness was cut for");
        // What is left of it is: 70 ms of round trip with 10 ms of wait.
        Office both(20000000); both.report(3, 70000, 0, 1, 10000); both.report(3, 95000, 0, 1, 10000); require(both.controller.target() < 20000000, "Office: a queue on the path hid behind a little lateness");
      }
      {  // Bursts at three times the target on a path of 15 Mbps: the pace goes to what arrived, at least 0.4 of it at a time.
        Office o(12000000); require(!o.controller.pace(o.now), "Office: a pace before anything was measured");
        o.report(36, 60000, 0, 0.42); o.report(36, 80000, 40, 0.42); o.rest(20);  // two seconds on, the page itself no longer counts as a stream that uses its target
        const int pace = o.controller.pace(o.now); require(pace >= 12000000 && pace <= 17000000 && o.controller.pacings() >= 1, "Office: the pace did not follow what arrived (" + std::to_string(pace) + ")");
        require(pace >= int(1.2 * o.controller.target()), "Office: the pace is below what the target itself needs");
        o.controller.pathChanged(); require(!o.controller.pace(o.now), "Office: a new path kept the old one's pace");
        Office before(12000000, false); before.report(36, 60000, 0, 0.42); before.report(36, 80000, 40, 0.42); require(!before.controller.pace(before.now), "Office: a pace without the rule");
      }
      {  // A stream that uses its target second after second keeps the pacer's own rate and the rules above.
        Office o(20000000); for (int n = 0; n < 30; ++n) o.report(20); o.report(30, 70000, 20, 0.6); o.report(30, 90000, 20, 0.6); require(!o.controller.pace(o.now), "Office: a game's bursts were paced"); }
      {  // The journal's gate (office_rate_record.hpp): a row when something happened, one a minute at most, each with what came since.
        using Gate = host::OfficeRateGate; Gate gate;
        require(!gate.changed(1000000, {0, 0, 0}, {0, 0, 0}, 8000000, 8000000, 0), "Office record: a row for nothing");
        const auto first = gate.changed(2000000, {0, 0, 0}, {1, 0, 0}, 8000000, 21600000, 0); require(first && *first == Gate::Row{21600, 8000, 0, 1, 0, 0}, "Office record: the first raise got no row of its own");
        require(!gate.changed(30000000, {1, 0, 0}, {1, 2, 0}, 21600000, 18000000, 24000000) && !gate.changed(61900000, {1, 2, 0}, {3, 2, 0}, 18000000, 20000000, 24000000), "Office record: more than one row within a minute");
        const auto next = gate.changed(62000000, {3, 2, 0}, {4, 2, 5}, 20000000, 22000000, 27000000); require(next && *next == Gate::Row{22000, 20000, 27000, 3, 2, 5}, "Office record: the next row does not carry what got none");
        require(!gate.changed(200000000, {4, 2, 5}, {4, 2, 5}, 22000000, 22000000, 0), "Office record: a row for what was told");
        const auto full = gate.changed(300000000, {4, 2, 6}, {4, 2, 6}, 22000000, 22000000, 0); require(full && *full == Gate::Row{22000, 22000, 0, 0, 0, 1}, "Office record: a full queue that was let be got no row");
      }
      std::cout << "{\"kind\":\"bitrate-controller-office\",\"passed\":22}\n";
    }
    udpLossPatterns();
    std::cout << "{\"kind\":\"bitrate-controller-sim-summary\",\"passed\":true,\"simulatedLink\":true,\"realRelay\":false,\"realEncoder\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
