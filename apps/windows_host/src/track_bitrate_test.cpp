// bitrate-adaptive-tracks-v1 (track_bitrate.hpp): the share split, the worker
// command, the session.start rule, and the session on a simulated link (two
// outputs, a FIFO bottleneck, client feedback every 100 ms). Simulated only:
// no relay, no encoder, no client.
#include "track_bitrate.hpp"
#include "track_tunnel.hpp"
#include <iostream>

using namespace host;
namespace {
int checks = 0;
void require(bool ok, const std::string& reason) { ++checks; if (!ok) throw std::runtime_error(reason); }

void split() {
  const std::vector<uint64_t> even{1920ull * 1080, 1920ull * 1080};
  // Both still: each keeps its part (nobody needs more).
  auto shares = splitTrackBitrate(20000000, even, {0, 0});
  require(shares == std::vector<int>{10000000, 10000000}, "still outputs: not their parts");
  // One moving at its part, one still: the moving one gets the other's unused part.
  shares = splitTrackBitrate(20000000, even, {10000000, 0});
  require(shares[0] == 20000000 && shares[1] == 10000000, "one moving: it did not get the still output's part");
  // Both moving: their parts.
  shares = splitTrackBitrate(20000000, even, {10000000, 9000000});
  require(shares == std::vector<int>{10000000, 10000000}, "both moving: not their parts");
  // Light use (typing) is no need: nothing is lent.
  shares = splitTrackBitrate(20000000, even, {2000000, 0});
  require(shares == std::vector<int>{10000000, 10000000}, "light use borrowed the other part");
  // A partly used part lends only what is left beyond 1.25 x its use.
  shares = splitTrackBitrate(40000000, even, {20000000, 8000000});
  require(shares[0] == 30000000 && shares[1] == 20000000, "partly used part: wrong loan");
  // Parts follow the areas.
  shares = splitTrackBitrate(50000000, {1920ull * 1080, 3840ull * 2160}, {0, 0});
  require(shares[0] == 10000000 && shares[1] == 40000000, "parts do not follow the areas");
  // Never below the encoder's minimum nor above the target.
  shares = splitTrackBitrate(2000000, {640ull * 360, 3840ull * 2160}, {0, 0});
  require(shares[0] == encoderMinimumBitrate && shares[1] <= 2000000, "a tiny output went below the encoder minimum");
  require(splitTrackBitrate(20000000, {}, {}).empty() && splitTrackBitrate(20000000, {1}, {}).empty(), "a malformed split was not empty");
}

void command() {
  const auto parsed = trackBitrateCommand(JsonParser::parse(R"({"type":"stream.tracks.bitrate","sessionId":"s","topologyEpoch":3,"tracks":[{"id":"0","bitrate":15000000},{"id":"1","bitrate":5000000}]})"));
  require(parsed && parsed->first == 3 && parsed->second.size() == 2 && parsed->second[0] == std::make_pair(uint8_t(0), 15000000) && parsed->second[1] == std::make_pair(uint8_t(1), 5000000), "command was not read");
  for (const char* bad : {R"({"topologyEpoch":0,"tracks":[{"id":"0","bitrate":15000000}]})", R"({"topologyEpoch":1,"tracks":[{"id":"2","bitrate":15000000}]})",
                          R"({"topologyEpoch":1,"tracks":[{"id":"0","bitrate":400000}]})", R"({"topologyEpoch":1,"tracks":[{"id":"0","bitrate":100000001}]})",
                          R"({"topologyEpoch":1,"tracks":[{"id":"0","bitrate":1500000.5}]})", R"({"topologyEpoch":1,"tracks":[{"id":"0","bitrate":1500000},{"id":"0","bitrate":1500000}]})",
                          R"({"topologyEpoch":1,"tracks":[]})", R"({"topologyEpoch":1})"})
    require(!trackBitrateCommand(JsonParser::parse(bad)), std::string("a malformed command was read: ") + bad);
}

void request() {
  const auto start = [](const std::string& extra) { return JsonParser::parse(R"({"type":"session.start","mediaProtocol":"tracks-v1","bitrate":20000000,"bitrateMax":100000000)" + extra + "}"); };
  const auto granted = adaptiveTracksBitrateRequest(start(R"(,"bitrateMode":"auto","bitrateTracksProtocol":"bitrate-adaptive-tracks-v1")"));
  require(granted.adaptive && granted.bitrate == 20000000 && granted.maximum == 100000000, "a granted session.start was not automatic");
  require(!adaptiveTracksBitrateRequest(start(R"(,"bitrateMode":"auto")")).adaptive, "auto without the marker was automatic");
  require(!adaptiveTracksBitrateRequest(start(R"(,"bitrateTracksProtocol":"bitrate-adaptive-tracks-v1")")).adaptive, "the marker without auto was automatic");
  require(!adaptiveTracksBitrateRequest(JsonParser::parse(R"({"bitrateMode":"auto","bitrateTracksProtocol":"bitrate-adaptive-tracks-v1","bitrate":20000000})")).adaptive, "one output took the tracks rule");
  // The one-output rule still leaves independent outputs fixed.
  require(!adaptiveBitrateRequest(start(R"(,"bitrateMode":"auto","bitrateTracksProtocol":"bitrate-adaptive-tracks-v1")")).adaptive, "the one-output controller took independent outputs");
  // The tunnel lets the client's feedback through only in such a session.
  require(trackTunnelControlAllowed("stream.feedback", false, true) && !trackTunnelControlAllowed("stream.feedback", false, false) && !trackTunnelControlAllowed("stream.feedback", true, false), "tunnel feedback rule");
  // A full tunnel queue is a stalled path (the connection ends as lost), never a protocol error; every track session holds 128 packets / 8 MiB.
  require(trackTunnelAdmission(false, 4096, 0, 0) == TrackTunnelAdmission::queued && trackTunnelAdmission(false, 4096, 127, 0) == TrackTunnelAdmission::queued, "tunnel: room was refused");
  require(trackTunnelAdmission(false, 4096, 128, 0) == TrackTunnelAdmission::full && trackTunnelAdmission(false, 4096, 3, 8u * 1024 * 1024 - 100) == TrackTunnelAdmission::full, "tunnel: a full queue was not full");
  require(trackTunnelAdmission(false, 0, 0, 0) == TrackTunnelAdmission::invalid && trackTunnelAdmission(true, 8193, 0, 0) == TrackTunnelAdmission::invalid && trackTunnelAdmission(false, 4u * 1024 * 1024 + 1, 0, 0) == TrackTunnelAdmission::invalid, "tunnel: an out-of-bounds packet was not invalid");
  require(trackTunnelAdmission(true, 8192, 200, 0) == TrackTunnelAdmission::full, "tunnel: a control text in a full queue was not full");
  require(trackTunnelAdaptive(start(R"(,"bitrateMode":"auto","bitrateTracksProtocol":"bitrate-adaptive-tracks-v1")")) && !trackTunnelAdaptive(start(R"(,"bitrateMode":"auto")")), "tunnel adaptive rule");
}

std::vector<uint8_t> packet(uint8_t kind, uint8_t track, uint32_t topology, uint64_t pts, size_t payload, bool tile = false) {
  std::vector<uint8_t> bytes(28 + payload, 0);
  bytes[0] = 'T'; bytes[1] = 'V'; bytes[2] = 'T'; bytes[3] = '1'; bytes[4] = kind; bytes[6] = track;
  for (int i = 0; i < 4; ++i) { bytes[8 + i] = uint8_t(topology >> (8 * i)); bytes[12 + i] = uint8_t(1 >> (8 * i)); bytes[24 + i] = uint8_t(uint32_t(payload) >> (8 * i)); }
  for (int i = 0; i < 8; ++i) bytes[16 + i] = uint8_t(pts >> (8 * i));
  if (tile && payload >= 4) { bytes[28] = 'T'; bytes[29] = 'S'; bytes[30] = 'L'; bytes[31] = '1'; }
  return bytes;
}
std::vector<uint8_t> text(const std::string& value) { return {value.begin(), value.end()}; }
std::string info(uint32_t topology, int w0 = 1920, int h0 = 1080, int w1 = 1920, int h1 = 1080) {
  return R"({"type":"stream.tracks.info","sessionId":"s","codec":"h264","topologyEpoch":)" + std::to_string(topology) + R"(,"fpsTarget":60,"bitrateTarget":20000000,"tracks":[{"id":"0","epoch":1,"width":)" + std::to_string(w0) + R"(,"height":)" + std::to_string(h0) +
         R"(,"primary":true,"bitrateTarget":10000000},{"id":"1","epoch":1,"width":)" + std::to_string(w1) + R"(,"height":)" + std::to_string(h1) + R"(,"primary":false,"bitrateTarget":10000000}]})";
}
std::map<uint8_t, int> rates(const std::string& command) {
  std::map<uint8_t, int> result; const auto parsed = trackBitrateCommand(JsonParser::parse(command));
  require(parsed.has_value(), "the session wrote a command the worker refuses: " + command);
  for (const auto& [id, rate] : parsed->second) result[id] = rate;
  return result;
}

void session() {
  uint64_t now = 1000; int wakes = 0;
  TrackBitrateSession rate; rate.clock([&] { return now; });
  rate.start("s", {}, 60, [&] { ++wakes; });
  require(!rate.active() && !rate.takeCommand(), "a fixed session ran the controller");
  rate.start("s", {true, 20000000, 100000000}, 60, [&] { ++wakes; });
  require(rate.active() && !rate.takeCommand(), "a command before the outputs were known");
  rate.outgoing(true, text(info(1)));
  auto command = rate.takeCommand();
  require(wakes >= 1 && command && rates(*command) == std::map<uint8_t, int>{{uint8_t(0), 10000000}, {uint8_t(1), 10000000}}, "the first topology's parts were not sent");
  require(command->find("\"topologyEpoch\":1") != std::string::npos && command->find("\"sessionId\":\"s\"") != std::string::npos, "the command does not name its session and topology");
  require(!rate.takeCommand(), "the same shares were sent twice");
  // Output 0 moves at its part for half a second, output 1 is still: the next split lends it output 1's part.
  for (int frame = 0; frame < 40; ++frame) { now += 16667; rate.outgoing(false, packet(1, 0, 1, now, 10000000 / 8 / 60)); }
  command = rate.takeCommand();
  require(command && rates(*command)[0] >= 19000000 && rates(*command)[1] == 10000000, "a moving output was not lent the still one's part");
  // Packets of another topology, audio, tiles and malformed packets count for the controller only.
  rate.outgoing(false, packet(2, 255, 1, now, 400));
  rate.outgoing(false, packet(1, 1, 7, now, 400));
  auto broken = packet(1, 0, 1, now, 400); broken.pop_back(); rate.outgoing(false, broken);
  // The statistics carry the session's rate and the shares.
  auto stats = JsonParser::parse(R"({"type":"stream.tracks.stats","sessionId":"s","topologyEpoch":1,"measuredMs":1000,"tracks":[{"id":"0","epoch":1,"capturedFps":60,"encodedFps":60,"bitrateKbps":1},{"id":"1","epoch":1,"capturedFps":0,"encodedFps":0,"bitrateKbps":0}]})");
  rate.annotate(stats);
  require(stats.get("bitrateTarget").number() == 20000000 && stats.get("bitrateMax").number() == 100000000, "the statistics do not carry the rate");
  const auto& rows = std::get<Json::Array>(stats.get("tracks").value);
  require(rows[0].get("bitrateTarget").number() >= 19000000 && rows[1].get("bitrateTarget").number() == 10000000, "the statistics do not carry the shares");
  auto other = JsonParser::parse(R"({"type":"stream.tracks.stats","sessionId":"x","topologyEpoch":1,"measuredMs":1000,"tracks":[]})");
  rate.annotate(other); require(std::holds_alternative<std::nullptr_t>(other.get("bitrateTarget").value), "another session's statistics were annotated");
  // A new topology (a resize): its outputs and a command for its new encoders.
  rate.outgoing(true, text(info(2, 3840, 2160, 1920, 1080)));
  command = rate.takeCommand();
  require(command && command->find("\"topologyEpoch\":2") != std::string::npos && rates(*command)[1] < rates(*command)[0], "a new topology got no command for its new encoders");
  // A 4K output raises the floor to the sum of the outputs' own floors (19.9 + 5.0 Mbps).
  require(rate.target() >= 24800000, "the floor is not the sum of the outputs' floors");
  // UDP (back on two 1080p outputs, floor 10 Mbps): both legs on it, then the leg feedback moves the controller.
  rate.outgoing(true, text(info(3))); require(rate.takeCommand().has_value(), "the third topology got no command");
  require(rate.udpPath("0", true) > 0, "a leg got no share");
  require(rate.udpFeedback("0", 20000, 400, 0) > 0, "leg feedback returned no share");
  rate.udpPath("1", true);
  for (int n = 0; n < 5; ++n) { now += 100000; rate.udpFeedback("0", 20000, 400, 0); rate.udpFeedback("1", 20000, 400, 0); }
  const int before = rate.target();
  now += 100000; rate.udpFeedback("0", 20000, 300, 100); now += 100000; rate.udpFeedback("1", 20000, 300, 100);
  require(rate.target() < before, "losses on both UDP legs did not lower the target");
  // The legs' reports of one round are one report: one lossy round is a single lossy report (15 % at most), not two in a row.
  require(rate.target() >= int(before * 0.84), "one lossy round was read as two lossy reports");
  // What arrived of what was sent, added over the legs: two rounds at a third decide at once, to about a third.
  for (int n = 0; n < 30; ++n) { now += 100000; rate.udpFeedback("0", 20000, 400, 0, 200000, 200000); rate.udpFeedback("1", 20000, 400, 0, 100000, 100000); }
  const int steady = rate.target();
  for (int n = 0; n < 2; ++n) { now += 100000; rate.udpFeedback("0", 20000, 130, 270, 66000, 200000); rate.udpFeedback("1", 20000, 130, 270, 34000, 100000); }
  require(rate.target() <= int(steady * 0.4) || rate.target() <= 10100000, "two rounds in which a third arrived did not take the target to what arrived");
  // A leg that says nothing holds the other's reports back for one of its own intervals only.
  for (int n = 0; n < 600 && rate.target() < 14000000; ++n) { now += 100000; rate.udpFeedback("0", 20000, 400, 0, 200000, 200000); rate.udpFeedback("1", 20000, 400, 0, 100000, 100000); for (int frame = 0; frame < 6; ++frame) { const size_t bytes = size_t(rate.target()) / 8 / 60; rate.outgoing(false, packet(1, 0, 3, now + uint64_t(frame) * 16000, bytes)); rate.written(bytes); } }
  const int alone = rate.target();
  require(alone >= 14000000, "a clear path did not let the target rise from its floor again");
  for (int n = 0; n < 4; ++n) { now += 100000; rate.udpFeedback("0", 20000, 100, 300, 50000, 200000); }
  require(rate.target() < alone, "a silent leg kept the other leg's losses from the controller");
  rate.stop();
  require(!rate.active() && !rate.takeCommand() && rate.udpFeedback("0", 1, 1, 0) == 0, "a stopped session still answered");
}

// A FIFO bottleneck of `capacity` with 20 ms propagation; each output codes its
// share as 60 frames a second while it moves; the client reports arrivals every
// 100 ms, as RemoteSession does; the worker applies each command at once.
struct Link {
  struct Item { uint64_t pts; size_t bytes; uint64_t leaveUs = 0; };
  uint64_t now = 1000; double capacity; std::deque<Item> queue; double credit = 0;
  std::vector<std::pair<uint64_t, uint64_t>> arrivals; uint64_t delivered = 0, lastReport = 1000;
  std::vector<double> delays;
  TrackBitrateSession rate; std::map<uint8_t, int> encoders{{uint8_t(0), 10000000}, {uint8_t(1), 10000000}};
  explicit Link(double bitsPerSecond) : capacity(bitsPerSecond) {
    rate.clock([this] { return now; });
    rate.start("s", {true, 20000000, 100000000}, 60, [] {});
    rate.outgoing(true, text(info(1)));
  }
  void run(int seconds, std::array<bool, 2> moving) {
    const uint64_t end = now + uint64_t(seconds) * 1000000;
    uint64_t nextFrame = now;
    while (now < end) {
      now += 1000;
      if (auto command = rate.takeCommand()) encoders = rates(*command);
      if (now >= nextFrame) {
        nextFrame += 16667;
        for (uint8_t id = 0; id < 2; ++id) if (moving[id]) {
          const auto bytes = packet(1, id, 1, now + id, size_t(encoders[id] / 8 / 60));
          rate.outgoing(false, bytes); queue.push_back({now + id, bytes.size()}); rate.written(bytes.size());
        }
      }
      credit += capacity / 8 / 1000;
      while (!queue.empty() && credit >= double(queue.front().bytes)) {
        credit -= double(queue.front().bytes);
        const auto arrived = now + 20000;
        arrivals.push_back({queue.front().pts, arrived}); delivered += queue.front().bytes;
        delays.push_back(double(arrived - queue.front().pts) / 1000);
        queue.pop_front();
      }
      if (queue.empty()) credit = std::min(credit, capacity / 8 / 100);
      if (now - lastReport >= 100000) {
        std::string frames = "[";
        for (size_t n = arrivals.size() > 64 ? arrivals.size() - 64 : 0; n < arrivals.size(); ++n) frames += (frames.size() > 1 ? "," : "") + std::string("[") + std::to_string(arrivals[n].first) + "," + std::to_string(arrivals[n].second) + "]";
        frames += "]";
        rate.feedback(JsonParser::parse(R"({"type":"stream.feedback","sessionId":"s","epoch":1,"frames":)" + frames + R"(,"bytes":)" + std::to_string(delivered) + R"(,"intervalUs":)" + std::to_string(now - lastReport) + R"(,"relayQueuedBytes":0})"));
        arrivals.clear(); delivered = 0; lastReport = now;
      }
    }
  }
  double p95() { auto copy = delays; std::sort(copy.begin(), copy.end()); return copy.empty() ? 0 : copy[copy.size() * 95 / 100]; }
};

void simulated() {
  // A fast path, one output moving (a map on one monitor, code on the other):
  // the rate rises well past the start and the moving output gets most of it.
  { Link link(200e6); link.run(30, {true, false});
    require(link.rate.target() >= 60000000, "fast path, one moving: the rate did not rise (" + std::to_string(link.rate.target()) + ")");
    require(link.encoders[0] >= 0.8 * link.rate.target(), "fast path, one moving: the moving output did not get most of the rate");
    std::cout << "{\"kind\":\"track-bitrate-sim\",\"case\":\"fast-one-moving\",\"targetMbps\":" << link.rate.target() / 1e6 << ",\"moving\":" << link.encoders[0] / 1e6 << ",\"still\":" << link.encoders[1] / 1e6 << "}\n"; }
  // A 30 Mbps path, both moving: the rate settles at the path and the queue stays short.
  { Link link(30e6); link.run(20, {true, true}); link.delays.clear(); link.run(20, {true, true});
    require(link.rate.target() <= 34000000, "30 Mbps, both moving: the rate stayed above the path (" + std::to_string(link.rate.target()) + ")");
    require(link.rate.target() >= 18000000, "30 Mbps, both moving: the rate fell far below the path (" + std::to_string(link.rate.target()) + ")");
    require(link.p95() <= 250, "30 Mbps, both moving: the delay stayed long (p95 " + std::to_string(link.p95()) + " ms)");
    require(std::abs(link.encoders[0] - link.encoders[1]) <= link.encoders[0] / 10, "30 Mbps, both moving: the shares are not even");
    std::cout << "{\"kind\":\"track-bitrate-sim\",\"case\":\"30mbps-both-moving\",\"targetMbps\":" << link.rate.target() / 1e6 << ",\"delayP95Ms\":" << link.p95() << "}\n"; }
  // The still output starts moving: the moving one gives back its loan.
  { Link link(200e6); link.run(20, {true, false}); link.run(2, {true, true});
    require(std::abs(link.encoders[0] - link.encoders[1]) <= link.encoders[0] / 10, "a second output started moving and did not get its part back");
    std::cout << "{\"kind\":\"track-bitrate-sim\",\"case\":\"second-starts\",\"targetMbps\":" << link.rate.target() / 1e6 << ",\"first\":" << link.encoders[0] / 1e6 << ",\"second\":" << link.encoders[1] / 1e6 << "}\n"; }
}
}

// path-edge-v1 (bitrate_controller.hpp, path_edge_record.hpp): both legs on UDP, the outputs use the target and it is
// being raised; then the legs' round trips rise 11 and 14 ms above their floor. One step back, and one journal row
// for the session's owner to write.
void edge() {
  uint64_t now = 1000;
  TrackBitrateSession rate; rate.clock([&] { return now; });
  rate.start("s", {true, 20000000, 100000000}, 60, [] {});
  rate.outgoing(true, text(info(1))); rate.udpPath("0", true); rate.udpPath("1", true);
  const auto round = [&](uint64_t rttUs) {
    for (int frame = 0; frame < 6; ++frame) { now += 16667; const size_t bytes = size_t(rate.target()) / 8 / 60 / 2; rate.outgoing(false, packet(1, 0, 1, now, bytes)); rate.outgoing(false, packet(1, 1, 1, now, bytes)); }
    rate.udpFeedback("0", rttUs, 400, 0, 100000, 100000); rate.udpFeedback("1", rttUs, 400, 0, 100000, 100000);
  };
  for (int n = 0; n < 20; ++n) round(20000);
  const int before = rate.target();
  require(before >= 30000000 && before < 100000000 && !rate.takeEdge(), "edge: fixture, a rate that is being raised");
  round(31000); require(rate.target() == before && !rate.takeEdge(), "edge: one round with a standing queue moved the rate");
  round(34000); const auto row = rate.takeEdge();
  require(rate.target() >= int(0.93 * before) && rate.target() <= int(0.96 * before), "edge: the legs' growing queue was not stepped back from");
  require(row && *row == PathEdgeGate::Row{uint32_t(before) / 1000, 14, 0} && !rate.takeEdge(), "edge: the step back left no journal row, or left it twice");
  // A new session starts its own record: its first step gets a row though the minute is not over.
  rate.start("s", {true, 20000000, 100000000}, 60, [] {});
  rate.outgoing(true, text(info(1))); rate.udpPath("0", true); rate.udpPath("1", true);
  for (int n = 0; n < 20; ++n) round(20000);
  round(31000); round(34000); require(rate.takeEdge().has_value(), "edge: a new session's first step back was held back by the session before it");
  // path-floor-v1: the way becomes 80 ms longer and stays so whatever is sent: one row, with how much longer.
  require(!rate.takeFloor(), "floor: a row without a longer way");
  const auto moving = [&](uint64_t rttUs) {  // What the two legs really carried in those 100 ms: it changes as the rate does.
    const uint32_t leg = uint32_t(rate.target() / 160);
    for (int frame = 0; frame < 6; ++frame) { now += 16667; rate.outgoing(false, packet(1, 0, 1, now, leg / 6)); rate.outgoing(false, packet(1, 1, 1, now, leg / 6)); }
    rate.udpFeedback("0", rttUs, 400, 0, leg, leg); rate.udpFeedback("1", rttUs, 400, 0, leg, leg);
  };
  for (int n = 0; n < 40; ++n) moving(100000);
  const auto longer = rate.takeFloor(); require(longer && longer->queueMs >= 79 && longer->queueMs <= 81 && longer->kbps && !rate.takeFloor(), "floor: the longer way left no journal row, or left it twice");
}

// office-rate-v1: both legs rest, then the outputs' pages go out at 24 Mbps in all and arrive. The target follows, each
// leg is told its share of the pace only when there is one, and the session's owner gets one journal row.
void office() {
  uint64_t now = 1000000;
  TrackBitrateSession rate; rate.clock([&] { return now; });
  rate.start("s", {true, 20000000, 100000000}, 60, [] {});
  rate.outgoing(true, text(info(1))); rate.udpPath("0", true); rate.udpPath("1", true);
  const auto round = [&](double mbps, uint64_t rttUs = 25000, uint32_t lost = 0, double share = 1, uint32_t lateUs = 0) {
    now += 100000; const auto sent = uint32_t(mbps * 1e6 / 80 / 2), arrived = uint32_t(sent * share);
    rate.udpFeedback("0", rttUs, arrived / 1200 + 1, lost, arrived, sent, lateUs); rate.udpFeedback("1", rttUs, arrived / 1200 + 1, lost, arrived, sent, lateUs);
  };
  for (int n = 0; n < 20; ++n) round(0.3);
  const int before = rate.target(); require(!rate.takeOffice() && !rate.udpPace("0") && !rate.udpPace("1"), "office: resting outputs left a row or a pace");
  round(3, 70000, 0, 1, 45000); round(3, 95000, 0, 1, 70000); require(rate.target() == before, "office: the Host's own lateness was cut for");
  for (int n = 0; n < 10; ++n) round(0.3);
  const double page = before * 3 / 1e6; round(page); round(page); for (int n = 0; n < 3; ++n) round(0.3);
  const auto row = rate.takeOffice();
  require(rate.target() >= int(2.4 * before) && rate.target() <= int(2.8 * before) && row && row->proofs == 1 && row->fromKbps == uint32_t(before) / 1000 && !rate.takeOffice(), "office: the outputs' pages did not raise the rate, or left no row (" + std::to_string(rate.target()) + ")");
  const double burst = rate.target() * 3 / 1e6; round(burst, 80000, 0, 0.3); round(burst, 90000, 40, 0.3);
  const int first = rate.udpPace("0"), second = rate.udpPace("1");
  require(first == second && first + second >= int(0.39 * burst * 1e6) && first + second <= int(0.91 * burst * 1e6), "office: the legs' paces are not shares of the path's (" + std::to_string(first) + ", " + std::to_string(second) + " of " + std::to_string(burst) + " Mbps)");
}

int main() {
  try {
    split(); command(); request(); session(); simulated(); edge(); office();
    std::cout << "{\"kind\":\"track-bitrate\",\"checks\":" << checks << ",\"simulatedLink\":true,\"realRelay\":false,\"realEncoder\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "FAILED: " << error.what() << '\n'; return 1; }
}
